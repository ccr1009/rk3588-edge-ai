#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
measure_stream.py —— RK3588 端侧 Agent「流式播报」延迟测量工具
================================================================================
回答一个问题：**如果改成边生成边播报，用户到底能提前多久听到第一句？**

指标
    指标 1  TTFT           从问题写进 stdin，到第一个「模型/应答 token」到达
    指标 2  首个可播报句    从问题写进 stdin，到第一句完整中文出现
                            （以 。！？ 结尾、≥8 字，且跳过所有框架行）
    指标 3  整轮结束        从问题写进 stdin，到 agent 重新打出 `EdgeAgent> `
    指标 4  句子时间线      每句出现的时刻 + 结束时刻，可直接贴文档

为什么这么写
    1. **真管道**：subprocess.Popen + stdin/stdout PIPE，一条读线程 `read()` 一返回
       就打 monotonic 时间戳再入队，主线程逐块消费。绝不用 subprocess.run /
       communicate() —— 那是一次性读完，时序全丢，TTFT 根本测不出来。
    2. **提示符没有换行**：`EdgeAgent> ` 是 `std::cout << ... << std::flush` 出来的，
       后面不跟 \\n。所以不能 readline() 等它（会一直阻塞到下一轮）。这里做的是
       流内子串匹配：出现 `EdgeAgent>` 就判定本轮结束，并且只在"尾巴可能是提示符
       前缀"时才扣住几个字符，避免 12 字节的标记被块边界切成两半。
    3. **框架行不参与断句**：`[perf]`、`====`、`----`、`[Agent 决策]`、`<tool_call>`、
       emoji 段标题、工具 Observation JSON …… 这些一旦被当成正文，第一句就会在
       0.1 秒"出现"，指标直接作废。做法是行级状态机：先判 fw / content，
       只有 content 行才进断句缓冲。
    4. **两段式输出**（见 lab/agent/rkllm_embodied_agent.cpp）：
         路径 A 调工具：`🤖 [Edge Agent 思考与决策]:` → <tool_call> → 观测 → `终局汇报`
         路径 B 不调工具：只有 `思考与决策`，**没有终局汇报**
       所以句子带段标记。汇总里的"首个可播报句"取**终局段**的第一句
       （思考段是模型的推理草稿，不该念给用户听）。
    5. **TTFT 的打点位置**：段标题之后那条 `----` 分隔线打完之后，程序才调
       rkllm_run()；所以分隔线之后的第一个字节就是第一个 token —— 那才是 TTFT。
       而整段输出最前面那几个字节是 `====` 和 emoji 标题，0.00x 秒就到了，
       毫无信息量，单独列出来只是为了说明"别拿它当 TTFT"。
    6. **每轮独立进程**：进程间 KV cache 不共享，NPU 上下文也必须彻底释放。
       流程：清残留 → sleep 6 s → 起进程 → 等就绪（约 40 s，**不计入指标**）
       → 提问 → 收流 → 发 "exit" 走 rkllm_destroy 优雅释放 NPU。

一个必须写下来的坑（真机上验证过）
    任务书里的 `pkill -9 -x rkllm_embodied_agent_p0` **匹配不上**。
    Linux 的 comm 只有 15 字符，这个二进制名有 24 字符，内核里存的是
    `rkllm_embodied_`；而 `pkill -x` 比的就是 comm（不带 -f）。所以那条命令
    rc=1、一个进程也杀不掉。本工具三种手段一起上：
      ① 原样执行任务书那条，并把 rc 打出来（证明它确实空跑）
      ② `pkill -9 -x rkllm_embodied_`（截断名，有效）
      ③ 扫 /proc/*/exe 按绝对路径杀（最可靠，也顺手杀掉 exe 被 rename 的残留）
    另外不要用 `pkill -f rkllm_embodied_agent_p0`：-f 比整条命令行，会把执行这条
    命令的 shell 自己也匹配上然后杀掉（踩过一次，输出当场断掉）。

用法
    /root/rknn_env/bin/python /root/measure_stream.py                  # 默认两问
    /root/rknn_env/bin/python /root/measure_stream.py "云台什么状态"    # 单问
    /root/rknn_env/bin/python /root/measure_stream.py --no-raw         # 不贴原始输出
    /root/rknn_env/bin/python /root/measure_stream.py --timeout 240 --gap 8

输出
    终端：每轮时间线 + 汇总表 + 原始输出（stdout 原样）
    文件：/root/measure_stream_logs/roundN.raw
"""

from __future__ import print_function

import argparse
import os
import platform
import queue
import re
import shlex
import signal
import subprocess
import sys
import threading
import time
import unicodedata
from datetime import datetime

BIN_DEFAULT = "/root/rkllm_deploy/rkllm_embodied_agent_p0"
CWD_DEFAULT = "/root/rkllm_deploy"
PROMPT = "EdgeAgent>"

END_PUNCT = u"。！？"
MIN_SENT_CHARS = 8
DECOR_CHARS = set(u"=-_*#~`")

# 框架行前缀：命中即整行丢弃，不参与断句
FW_PREFIXES = [
    u"[perf]", u"[Init]", u"[Mode]", u"[Agent]",
    u"I rkllm:", u"E rkllm:", u"W rkllm:", u"D rkllm:",
    u"\U0001F464",  # 👤
    u"\U0001F916",  # 🤖
    u"\u2699",      # ⚙ (后面常跟 FE0F)
    u"\U0001F50D",  # 🔍
    u"\u26A0",      # ⚠
    u"\u26A1",      # ⚡
    u"\U0001F4AC",  # 💬
    u"\U0001F525",  # 🔥
    u"\U0001F9F9",  # 🧹
    u"\u274C",      # ❌
    u"\U0001F680",  # 🚀
    u"<tool_call>", u"</tool_call>", u"<function=", u"</function>",
    u"<parameter=", u"</parameter>", u"<tool_response>", u"</tool_response>",
    PROMPT,
]


# --------------------------------------------------------------------------- 小工具
def now():
    return time.monotonic()


def dwidth(s):
    w = 0
    for ch in s:
        w += 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1
    return w


def pad(s, width):
    d = dwidth(s)
    if d > width:
        out = u""
        for ch in s:
            if dwidth(out + ch) > width - 1:
                out += u"…"
                break
            out += ch
        s = out
        d = dwidth(s)
    return s + u" " * max(0, width - d)


def clear_rule(ch=u"─", n=78):
    return ch * n


def visible_len(s):
    return len(re.sub(r"\s+", "", s))


def cjk_count(s):
    return sum(1 for c in s if u"\u4e00" <= c <= u"\u9fff")


def clean_sentence(s):
    # ★ 只去 Markdown 装饰符。曾经把 "~" 也列进来，结果模型的 "85%~60%"
    #   被打成 "85%60%" —— 断句工具篡改正文是最不该犯的错。
    s = re.sub(u"[*`#>]", "", s)
    s = re.sub(u"^\\s*[-+]\\s*", "", s)
    s = re.sub(r"\s+", " ", s)
    return s.strip()


def bad_chars(seg):
    for bad in (u'{', u'}', u'<', u'>', u'=', u'"', u'\\', u'|'):
        if bad in seg:
            return True
    return False


def looks_speakable(seg):
    """
    只留「能直接念出来」的句子。
    除长度和句末标点，还要挡掉像 JSON / 参数 / XML 的东西 —— 工具观测也常以
    中文句号结尾（"…已被拒绝。"），光看标点会把它当成播报句。
    """
    if visible_len(seg) < MIN_SENT_CHARS:
        return False
    if cjk_count(seg) < 4:
        return False
    return not bad_chars(seg)


def speak_segments(sentences):
    """
    按生产 voice_gateway.cpp 的 split_sentences() 规则算出"首段"：
        ① 按 。！？； 切句（本工具已在 sentences 里做完）
        ② 若某句 > 45 字节（≈15 字），在它的第一个逗号处再切一刀
    （生产代码还要求逗号位置 >= 12 字节，避免切出太碎的片段；这里照抄。）
    返回 [{t, text, section}]，每句一条，t 是"这一段最后一个字节到齐"的时刻。
    """
    out = []
    for s in sentences:
        text = s["text"]
        nbytes = len(text.encode("utf-8"))
        if nbytes > 45 and s.get("comma_t") is not None:
            head = s.get("comma_text") or u""
            if len(head.encode("utf-8")) >= 12:
                out.append({"t": s["comma_t"], "text": head + u"，",
                            "section": s["section"], "whole": text})
                continue
        out.append({"t": s["t"], "text": text, "section": s["section"],
                    "whole": text})
    return out


def extract(pattern, text, default=u""):
    m = re.search(pattern, text)
    return m.group(1) if m else default


def machine():
    try:
        return os.uname().machine
    except AttributeError:
        return platform.machine()


# --------------------------------------------------------------------------- 断句状态机
class RoundParser(object):
    """把一条输出流切成「框架行 / 正文行」，并在正文里做增量断句。"""

    def __init__(self):
        self.line = u""
        self.line_kind = None        # None=未判定 / "fw" / "content"
        self.pending = u""           # 断句缓冲（跨行保留，短句向前合并）
        self.sentences = []          # [{"t","text","section"}]
        self.segments = []           # 首段口径：[{"t","text","section"}]，在第一个逗号处切
        self.section = "none"        # none / think / final
        self.seen_final = False
        self.seen_think = False
        self.perf = []               # 原样的 [perf] 行
        self.raw_lines = []          # [(t, 原始行)]
        self.pending_t = None        # 当前断句缓冲第一字符的时刻
        self.sent_start_t = None     # 当前句开始的时刻
        self.first_comma_t = None    # 当前句第一个逗号到达的时刻（首段口径用）
        self.first_comma_text = u""
        self.first_byte_t = None
        self.ttft_t = None           # 第一个模型/应答 token
        self.final_first_t = None    # 终局汇报段第一个字节（有工具调用时，这才是"最早可能有内容"的时刻）
        self.path = "unknown"        # "fast" / "llm"
        self.notes = []
        self._await_sep = False      # 刚读到段标题，等它下面那条 ----
        self._model_pending = False  # 分隔线已过，下一个字节就是 token

    # -- 行分类 --------------------------------------------------------------
    def _classify(self, line):
        s = line.lstrip()
        if not s:
            return None
        core = s.strip()
        # 纯分隔线（==== / ---- / ****）：本函数是逐字节调用的，
        # 只收到一个 "-" 时既不能判 content（后面可能是一整条分隔线），
        # 也不能判 fw（也可能是正文里的列表符号）—— 攒够 3 个再定。
        if core and all(c in DECOR_CHARS for c in core):
            return "fw" if len(core) >= 3 else None
        for p in FW_PREFIXES:
            if s.startswith(p):
                return "fw"
        for p in FW_PREFIXES:
            if p.startswith(s):
                return None       # 可能是某个框架标记的开头，继续等
        return "content"

    # -- 每字符 --------------------------------------------------------------
    def feed(self, text, t):
        for ch in text:
            if self.first_byte_t is None:
                self.first_byte_t = t
            # 段标题的 ---- 之后，第一个字节 = 第一个模型 token = TTFT
            if not self.line and self._model_pending:
                self._model_pending = False
                if self.ttft_t is None:
                    self.ttft_t = t
                if self.section == "final" and self.final_first_t is None:
                    self.final_first_t = t
            self.line += ch
            if self.line_kind is None:
                self.line_kind = self._classify(self.line)
                if self.line_kind == "content":
                    # ★ 定性的那一刻，把这行**已经收到的全部字符**补喂一遍。
                    #   第一版只喂当次字符，于是行首那几个"还判不出类别"的字
                    #   （ESP32 的 E、S）永远进不了断句缓冲 ——
                    #   实测首句被打成 "SP32 云台插着…"，前两个字凭空消失。
                    for c in self.line:
                        self._scan(u" " if c == u"\n" else c, t)
            elif self.line_kind == "content":
                self._scan(u" " if ch == u"\n" else ch, t)
            if ch == u"\n":
                self._end_line(t)

    def _scan(self, ch, t):
        if not self.pending:
            self.pending_t = t
            self.sent_start_t = t
        self.pending += ch

        # ★ 首段口径 —— 严格复刻生产 voice_gateway.cpp 的 split_sentences()：
        #     ① 按 。！？； 切句
        #     ② 若**首句** > 45 字节（≈15 字），在它的**第一个逗号**处再切一刀
        #   注意 ② 是对**整句长度**做的判断，不是对逗号前半段。所以这里只记
        #   "第一个逗号到达的时刻"，等整句收尾时再按真实字节数决定用哪个时刻
        #   （见 _finish_sentence 里写进 sentences 的 first_comma_t）。
        #   一开始我写成"见逗号就切"，把 ：；、 也算进去了，切出
        #   "开发板硬件状态（SOC）" 这种半截片段（实测 10.14 s）——
        #   比生产实际乐观。口径必须跟着生产代码走，不能自己发明。
        if self.first_comma_t is None and ch == u"，":
            self.first_comma_t = t
            self.first_comma_text = clean_sentence(self.pending[:-1])

        if ch not in END_PUNCT:
            # 兜底：模型吐了一长串没标点的东西（JSON 残片、英文、代码），
            # 不能让缓冲无限膨胀，然后在下一个 。 处被误断成"一句"
            if len(self.pending) > 400:
                self.pending = u""
            return
        seg = self.pending.strip()
        if looks_speakable(seg):
            text = clean_sentence(seg)
            self.sentences.append({
                "t": t, "text": text, "section": self.section,
                "bytes": len(text.encode("utf-8")),
                "comma_t": self.first_comma_t,
                "comma_text": self.first_comma_text,
            })
            self.pending = u""
            self.first_comma_t = None
            self.first_comma_text = u""
        elif visible_len(seg) >= MIN_SENT_CHARS:
            self.pending = u""     # 够长但不像人话：丢掉，别污染第一句
        # 不足 8 字：留在缓冲里跟下一句合并（"好。" + "云台在跑。" → 一句）

    def _end_line(self, t):
        raw = self.line.rstrip(u"\r\n")
        self.raw_lines.append((t, raw))
        stripped = raw.strip()

        if u"思考与决策" in raw:
            self.section, self.pending = "think", u""
            self.seen_think = True
            self._await_sep = True
        elif u"终局汇报" in raw:
            self.section, self.pending = "final", u""
            self.seen_final = True
            self._await_sep = True
        elif u"👤 [User]" in raw:
            self.section, self.pending = "none", u""
            self._await_sep = False
        elif self._await_sep:
            self._await_sep = False
            if stripped and all(c in DECOR_CHARS for c in stripped):
                self._model_pending = True       # 分隔线过了，下一个字节是 token
            elif stripped:
                # 没有分隔线：本行第一个字节就是答案（保住 TTFT 不丢）
                self.ttft_t = self.ttft_t if self.ttft_t is not None else t
                self._model_pending = False

        if raw.startswith(u"[perf]"):
            self.perf.append(raw)
            self.path = "llm"
        if u"快速通道" in raw:
            self.path = "fast"
        if u"[Agent]" in raw and u"重复调用" in raw:
            self.notes.append(stripped)
        self.line = u""
        self.line_kind = None


# --------------------------------------------------------------------------- 子进程
class Session(object):
    """
    Agent 子进程的读写封装。

    ★ 为什么用「读线程 + 队列」而不是 select()：
      读线程里 `read()` 一返回就打 monotonic 时间戳再入队，主线程只消费，
      时刻更贴近内核把字节交过来的那一刻；而且对平台无依赖
      （select 在 Windows 上对管道是直接不支持的）。
    """

    def __init__(self, cmd, cwd):
        env = dict(os.environ)
        env.setdefault("LANG", "C.UTF-8")
        env.setdefault("LC_ALL", "C.UTF-8")
        argv = list(cmd) if isinstance(cmd, (list, tuple)) else shlex.split(cmd)
        self.argv = argv
        self.err_chunks = []
        self.p = subprocess.Popen(
            argv, cwd=cwd,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            bufsize=0, env=env,
        )
        self.t_start = now()
        self.q = queue.Queue()
        threading.Thread(target=self._pump_stdout, daemon=True).start()
        threading.Thread(target=self._pump_stderr, daemon=True).start()

    def _pump_stdout(self):
        while True:
            try:
                data = self.p.stdout.read(65536)
            except Exception:
                data = b""
            t = now()
            if not data:
                self.q.put((t, b""))
                return
            self.q.put((t, data))

    def _pump_stderr(self):
        while True:
            try:
                b = self.p.stderr.read(65536)
            except Exception:
                return
            if not b:
                return
            self.err_chunks.append(b)

    def stderr_text(self):
        return b"".join(self.err_chunks).decode("utf-8", "replace")

    def write(self, text):
        self.p.stdin.write(text.encode("utf-8"))
        self.p.stdin.flush()

    def _next(self, t0, timeout):
        """取下一块：('data', t, text) / ('wait', None, '') / ('eof'|'timeout', ...)."""
        remain = timeout - (now() - t0)
        if remain <= 0:
            return "timeout", None, u""
        try:
            t, data = self.q.get(timeout=min(remain, 0.5))
        except queue.Empty:
            return "wait", None, u""
        if not data:
            return "eof", t, u""
        return "data", t, data.decode("utf-8", "replace")

    @staticmethod
    def _split_hold(buf):
        """只在尾巴可能截断提示符时扣住几个字符。"""
        for k in range(min(len(buf), len(PROMPT) - 1), 0, -1):
            if PROMPT.startswith(buf[-k:]):
                return buf[:-k], buf[-k:]
        return buf, u""

    def drain_until_prompt(self, timeout):
        """读到出现 EdgeAgent> 为止（启动/预热阶段）。"""
        buf, parts, t0 = u"", [], now()
        while True:
            kind, t, text = self._next(t0, timeout)
            if kind == "timeout":
                return False, u"".join(parts) + buf, None, \
                    u"超时（%.0f s 内没等到提示符）" % timeout
            if kind == "wait":
                if self.p.poll() is not None and self.q.empty():
                    return False, u"".join(parts) + buf, None, \
                        u"进程提前退出（rc=%s）" % self.p.returncode
                continue
            if kind == "eof":
                return False, u"".join(parts) + buf, None, u"EOF（进程死了）"
            buf += text
            idx = buf.find(PROMPT)
            if idx >= 0:
                parts.append(buf[:idx])
                return True, u"".join(parts), t, "prompt"
            keep, tail = self._split_hold(buf)
            parts.append(keep)
            buf = tail

    def stream_round(self, parser, timeout):
        """本轮：边读边喂 parser，遇到提示符收工。"""
        buf, t0 = u"", now()
        while True:
            kind, t, text = self._next(t0, timeout)
            if kind == "timeout":
                return False, None, u"超时（%.0f s 内没回到提示符）" % timeout
            if kind == "wait":
                if self.p.poll() is not None and self.q.empty():
                    return False, None, u"进程提前退出（rc=%s）" % self.p.returncode
                continue
            if kind == "eof":
                return False, None, u"EOF"
            buf += text
            idx = buf.find(PROMPT)
            if idx >= 0:
                if buf[:idx]:
                    parser.feed(buf[:idx], t)
                return True, t, "prompt"
            keep, tail = self._split_hold(buf)
            if keep:
                parser.feed(keep, t)
            buf = tail

    def graceful_exit(self, wait_s=15.0):
        """发 exit 让 rkllm_destroy 正常释放 NPU —— 比直接 -9 更不容易触发 errno 14。"""
        try:
            self.write(u"exit\n")
        except OSError:
            pass
        t0 = now()
        while now() - t0 < wait_s:
            if self.p.poll() is not None:
                return True
            time.sleep(0.2)
        return False

    def hard_kill(self):
        try:
            if self.p.poll() is None:
                self.p.kill()
        except Exception:
            pass
        try:
            self.p.wait(timeout=5)
        except Exception:
            pass


# --------------------------------------------------------------------------- 残留清理
def comm_of(path_or_name):
    """内核 comm 字段上限 15 字符（TASK_COMM_LEN-1），pkill -x 比的就是它。"""
    return os.path.basename(path_or_name)[:15]


def kill_residuals(cmd, gap, log):
    argv = list(cmd) if isinstance(cmd, (list, tuple)) else shlex.split(cmd)
    base = os.path.basename(argv[0])
    killed = []

    # ① 任务书原样那条（在这块板子上必然 rc=1）
    try:
        r = subprocess.Popen(["pkill", "-9", "-x", base],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        r.communicate()
        if r.returncode == 0:
            log("  pkill -9 -x %s → rc=0（命中）" % base)
        else:
            log("  pkill -9 -x %s → rc=%d（没匹配到：comm 被内核截断成 %r）"
                % (base, r.returncode, comm_of(base)))
    except OSError:
        log("  ! 没有 pkill，跳过")

    # ② 截断后的 comm（真正有效的那个）
    try:
        r = subprocess.Popen(["pkill", "-9", "-x", comm_of(base)],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        r.communicate()
        if r.returncode == 0:
            log("  pkill -9 -x %s → rc=0（命中并已杀）" % comm_of(base))
    except OSError:
        pass

    # ③ 扫 /proc/*/exe 按绝对路径杀（最可靠）
    me = os.getpid()
    try:
        entries = os.listdir("/proc")
    except OSError:
        entries = []
    for name in entries:
        if not name.isdigit():
            continue
        pid = int(name)
        if pid == me:
            continue
        try:
            exe = os.readlink("/proc/%d/exe" % pid)
        except OSError:
            continue
        exe = exe.replace(" (deleted)", "")
        if exe == base or os.path.basename(exe) == base:
            try:
                os.kill(pid, signal.SIGKILL)
                killed.append(pid)
            except OSError:
                pass

    if not entries:
        log("  /proc 不可读（非 Linux），跳过 exe 扫描")
    elif killed:
        log("  /proc/*/exe 扫描 → SIGKILL pid %s" % ",".join(str(p) for p in killed))
    else:
        log("  /proc/*/exe 扫描 → 无残留")

    time.sleep(gap)
    return killed


# --------------------------------------------------------------------------- 环境探针
def env_probe():
    bits = []
    for svc in ("gimbal-tracker", "edgevision", "voice-gateway"):
        try:
            r = subprocess.Popen(["systemctl", "is-active", svc],
                                 stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            out, _ = r.communicate()
            bits.append("%s=%s" % (svc, out.decode("utf-8", "replace").strip() or "?"))
        except OSError:
            pass
    try:
        with open("/sys/kernel/debug/rknpu/load") as f:
            bits.append("NPU " + f.read().strip())
    except IOError:
        pass
    return " | ".join(bits) if bits else "（非板端环境，探针跳过）"


# --------------------------------------------------------------------------- 单轮
def run_one(cmd, cwd, question, args, idx, total, log):
    log("")
    log(clear_rule(u"━"))
    log(u"[第 %d/%d 轮] 问题: %s" % (idx, total, question))
    log(clear_rule(u"─"))
    env = env_probe()
    if env:
        log("  环境: " + env)

    kill_residuals(cmd, args.gap, log)

    sess = Session(cmd, cwd)
    log(u"  进程已起 (pid=%d)，等预热就绪…" % sess.p.pid)

    ok, boot, t_prompt, why = sess.drain_until_prompt(args.boot_timeout)
    if not ok:
        log(u"  ✗ 启动失败: " + why)
        tail = (boot or u"").strip().splitlines()[-14:]
        if tail:
            log(u"  启动输出尾部:")
            for ln in tail:
                log(u"    | " + ln)
        err = sess.stderr_text().strip()
        if err:
            log(u"  stderr 尾部:")
            for ln in err.splitlines()[-10:]:
                log(u"    | " + ln)
        sess.hard_kill()
        return None

    startup = t_prompt - sess.t_start
    warm = extract(u"完成，耗时 (\\d+)s", boot)
    log(u"  启动→就绪: %.2f s%s（**不计入指标**）"
        % (startup, (u"，其中预热 %s s" % warm) if warm else u""))
    if u"已就绪" not in boot:
        log(u"  ⚠ 没看到「已就绪」标语，照常继续（以 EdgeAgent> 为准）")

    parser = RoundParser()
    t0 = now()
    sess.write(question + u"\n")
    ok, t_end, why = sess.stream_round(parser, args.timeout)
    if not ok:
        log(u"  ✗ 本轮收流失败: " + why)

    # ---- 选口径 ----------------------------------------------------------
    sentences = parser.sentences
    final_sents = [s for s in sentences if s["section"] == "final"]
    if parser.seen_final and final_sents:
        speak = final_sents
        src = u"终局汇报段"
    else:
        speak = sentences
        src = (u"思考段（本轮没有终局汇报 → 路径 B）"
               if parser.seen_think else u"正文")

    # 首段口径：严格按生产 voice_gateway.cpp split_sentences() 复刻
    allsegs = speak_segments(sentences)
    final_segs = [s for s in allsegs if s["section"] == "final"]
    if parser.seen_final and final_segs:
        speak_seg = final_segs
    else:
        speak_seg = allsegs

    ttft_any = (parser.first_byte_t - t0) if parser.first_byte_t else float("nan")
    ttft = (parser.ttft_t - t0) if parser.ttft_t else float("nan")
    ttft_final = (parser.final_first_t - t0) if parser.final_first_t else float("nan")
    t_speak = (speak[0]["t"] - t0) if speak else float("nan")
    t_seg = (speak_seg[0]["t"] - t0) if speak_seg else float("nan")
    t_done = (t_end - t0) if t_end else float("nan")

    # ---- 指标 4：时间线（文档可直接贴）----------------------------------
    log("")
    log(u"  ── 时间线（t=0 = 问题写进 stdin 的那一刻）──")
    if parser.first_byte_t:
        log(u"    t=%.3fs  首个字节（只是 ==== 和 emoji 标题，无信息量，不算 TTFT）"
            % ttft_any)
    if parser.ttft_t:
        log(u"    t=%.3fs  TTFT（第一个模型 token）" % ttft)
    if parser.final_first_t and parser.final_first_t != parser.ttft_t:
        log(u"    t=%.3fs  终局段首个字节（工具链跑完、开始说人话）" % ttft_final)
    for k, s in enumerate(sentences, 1):
        tag = u"" if s["section"] == "final" else \
            (u"   [思考段]" if s["section"] == "think" else u"   [?段]")
        log(u"    t=%.2fs  第%d句: \"%s\"%s" % (s["t"] - t0, k, s["text"], tag))
    if not sentences:
        log(u"    （整轮没有出现任何 ≥%d 字的完整句子）" % MIN_SENT_CHARS)
    if t_end:
        log(u"    t=%.2fs  结束" % t_done)

    if speak_seg and speak and speak_seg[0]["t"] < speak[0]["t"]:
        log("")
        log(u"  ── 首段口径（对齐 voice_gateway.cpp split_sentences：首段过长就在第一个逗号处切一刀）──")
        for k, s in enumerate(speak_seg[:6], 1):
            log(u"    t=%.2fs  首段%d: \"%s\"" % (s["t"] - t0, k, s["text"]))

    path_zh = {"fast": u"快速通道（规则命中，跳过 LLM）",
               "llm": u"LLM（模型生成）",
               "unknown": u"未识别"}[parser.path]
    log("")
    log(u"  路径: " + path_zh)
    for p in parser.perf:
        log(u"  " + p)
    for n in parser.notes:
        log(u"  ⚠ " + n)
    log(u"  口径: 首个可播报句取「%s」" % src)
    if sentences and t_end:
        log(u"  整句口径: TTFT %.3f s │ 首句 %.2f s │ 结束 %.2f s │ 可省 %.2f s (%.0f%%)"
            % (ttft, t_speak, t_done, t_done - t_speak,
               100.0 * (t_done - t_speak) / t_done if t_done > 0 else 0))
    if speak_seg and t_end:
        log(u"  首段口径: 首段 %.2f s │ 结束 %.2f s │ 可省 %.2f s (%.0f%%)"
            u"  ← 对齐生产 split_sentences，TTS 实际播的就是这个"
            % (t_seg, t_done, t_done - t_seg,
               100.0 * (t_done - t_seg) / t_done if t_done > 0 else 0))
    if args.raw:
        log("")
        log(u"  ── 原始输出（stdout 原样；尾部提示符已去掉）──")
        body = u"\n".join(l for _, l in parser.raw_lines)
        for ln in body.splitlines():
            log(u"  | " + ln)

    try:
        os.makedirs(args.logdir, exist_ok=True)
        rawp = os.path.join(args.logdir, "round%d.raw" % idx)
        with open(rawp, "w", encoding="utf-8") as f:
            f.write(u"\n".join(l for _, l in parser.raw_lines) + u"\n")
        log(u"  原始日志: " + rawp)
    except Exception as e:
        log(u"  ! 写日志失败: %s" % e)

    log("")
    if sess.graceful_exit():
        log(u"  进程已优雅退出（rkllm_destroy 释放 NPU）")
    else:
        log(u"  ⚠ 优雅退出超时，SIGKILL")
        sess.hard_kill()

    return {
        "q": question,
        "path": parser.path,
        "startup": startup,
        "ttft_any": ttft_any,
        "ttft": ttft,
        "ttft_final": ttft_final,
        "speak": t_speak,
        "seg": t_seg,
        "end": t_done,
        "n_sent": len(sentences),
        "n_final": len(final_sents),
        "src": src,
        "sentences": [(s["t"] - t0, s["text"], s["section"]) for s in sentences],
        "segments": [(s["t"] - t0, s["text"], s["section"]) for s in speak_seg],
        "perf": parser.perf,
    }


# --------------------------------------------------------------------------- 汇总
def print_summary(results, log):
    rs = [r for r in results if r]
    if not rs:
        log("")
        log(u"（没有成功的轮次，不汇总）")
        return
    log("")
    log(clear_rule(u"═"))
    log(u"汇总（口径：t=0 = 问题写进 stdin；启动/预热不计入）")
    log(clear_rule(u"═"))
    cols = [(u"问题", 26), (u"路径", 6), (u"TTFT", 9), (u"首句", 9),
            (u"首段", 9), (u"整轮结束", 10), (u"整句可省", 10), (u"首段可省", 10)]
    log(u"".join(pad(c, w) for c, w in cols))
    log(clear_rule(u"─"))
    for r in rs:
        cells = [
            pad(r["q"], 26),
            pad(u"快速" if r["path"] == "fast" else (u"LLM" if r["path"] == "llm" else u"?"), 6),
            pad(u"%.3f s" % r["ttft"], 9),
            pad(u"%.2f s" % r["speak"], 9),
            pad(u"%.2f s" % r["seg"], 9),
            pad(u"%.2f s" % r["end"], 10),
            pad(u"%.2f s" % (r["end"] - r["speak"]), 10),
            pad(u"%.2f s" % (r["end"] - r["seg"]), 10),
        ]
        log(u"".join(cells))
    log(clear_rule(u"─"))
    log(u"注:「首句」= 第一句 ≥%d 字、以 。！？ 结尾的完整中文（跳过所有框架行）。"
        % MIN_SENT_CHARS)
    log(u"    「首段」= 严格复刻 voice_gateway.cpp split_sentences()：某句 >45 字节时")
    log(u"             在其第一个逗号处切一刀（且切点 ≥12 字节），TTS 播的是这一段。")
    log(u"    有终局汇报段以终局段为准；没有（路径 B）才用思考段。")
    log(u"    「可省」= 整轮结束 − 首句/首段，即边生成边播报能省下的等待时间。")

    log("")
    log(u"结论")
    for r in rs:
        save = r["end"] - r["speak"]
        save_seg = r["end"] - r["seg"]
        if r["path"] == "fast":
            log(u"  · %s：整轮 %.3f s，首句 %.3f s。快速通道不经过 LLM，"
                u"没有「省」的空间，只能当对照。" % (r["q"], r["end"], r["speak"]))
        else:
            log(u"  · %s：整句 %.2f s / 首段 %.2f s / 整轮 %.2f s"
                % (r["q"], r["speak"], r["seg"], r["end"]))
            log(u"      边生成边播报 → 用户第 %.2f 秒开口（按生产中实际播的首段算），"
                u"比等整轮省 %.2f s（%.0f%%）。"
                % (r["seg"], save_seg,
                   100.0 * save_seg / r["end"] if r["end"] > 0 else 0))
            log(u"      若按「整句」口径（不切逗号）则是 %.2f s，省 %.2f s（%.0f%%）——"
                u"但这个口径偏保守，不是生产实际行为。"
                % (r["speak"], save,
                   100.0 * save / r["end"] if r["end"] > 0 else 0))


# --------------------------------------------------------------------------- main
def main():
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    ap = argparse.ArgumentParser(
        description=u"RK3588 端侧 Agent 流式播报延迟测量",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("questions", nargs="*", help=u"要测的问题（可多个）；缺省用默认两问")
    ap.add_argument("--bin", default=BIN_DEFAULT, help=u"agent 二进制（可带参数，按 shell 拆分）")
    ap.add_argument("--cwd", default=CWD_DEFAULT, help=u"工作目录（必须是模型所在目录）")
    ap.add_argument("--timeout", type=float, default=180.0, help=u"单轮收流超时秒数")
    ap.add_argument("--boot-timeout", type=float, default=180.0, help=u"启动+预热超时秒数")
    ap.add_argument("--gap", type=float, default=6.0, help=u"杀残留后等待秒数（默认 6，防 errno 14）")
    ap.add_argument("--logdir", default="/root/measure_stream_logs", help=u"原始日志目录")
    ap.add_argument("--no-raw", dest="raw", action="store_false", help=u"不打印原始输出")
    ap.set_defaults(raw=True)
    args = ap.parse_args()

    qs = args.questions or [u"云台什么状态", u"开发板现在运行状况怎么样"]

    def log(s=u""):
        print(s)
        sys.stdout.flush()

    log(clear_rule(u"═"))
    log(u" RK3588 端侧 Agent · 流式播报延迟测量")
    log(u" 时间    : " + datetime.now().strftime("%Y-%m-%d %H:%M:%S"))
    log(u" 二进制  : " + args.bin)
    log(u" 工作目录: " + args.cwd)
    log(u" 环境    : Python %s / %s / %s" % (sys.version.split()[0], machine(),
                                            platform.platform()))
    log(clear_rule(u"═"))
    log(u" 口径")
    log(u"  · t=0：问题（含换行）写进 agent stdin 的那一刻")
    log(u"  · 启动与预热（约 40 s）不计入任何指标")
    log(u"  · TTFT：段标题下面那条 ---- 之后的第一个字节（= 第一个模型 token）")
    log(u"  · 首句：跳过 [perf]/----/====/[Agent 决策]/<tool_call>/观测 JSON 等框架行")
    log(u"  · 每轮独立进程、独立 KV cache，两轮都是冷启动后的首轮")

    results = []
    try:
        for i, q in enumerate(qs, 1):
            results.append(run_one(args.bin, args.cwd, q, args, i, len(qs), log))
        print_summary(results, log)
    except KeyboardInterrupt:
        log(u"\n中断。")

    log("")
    log(clear_rule(u"═"))
    log(u" 测量结束: " + datetime.now().strftime("%Y-%m-%d %H:%M:%S"))
    log(clear_rule(u"═"))


if __name__ == "__main__":
    main()
