#include "dashboard_media.hpp"
#include "rk_mpi.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/bsf.h>
#include <libswscale/swscale.h>
}

#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <thread>

namespace edgevision::dashboard {
namespace {
void check(int ret, const char* action) {
    if (ret < 0) throw std::runtime_error(std::string(action) + ": " + std::to_string(ret));
}

void sync_read(int fd, bool begin) {
    dma_buf_sync request{};
    request.flags = DMA_BUF_SYNC_READ | (begin ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END);
    int rc;
    do { rc = ioctl(fd, DMA_BUF_IOCTL_SYNC, &request); } while (rc < 0 && errno == EINTR);
    if (rc < 0) throw std::runtime_error("DMA_BUF_IOCTL_SYNC: " + std::to_string(errno));
}
}  // namespace

// libavformat 只做解封装。MP4 的 AVC 长度前缀和 SPS/PPS 由 BSF 转成 Annex B，
// 每次只提交一个完整访问单元，解码与显示顺序重排均由 MPP 完成。
struct MppVideo::Impl {
    AVFormatContext* format = nullptr;
    AVStream* stream = nullptr;
    AVBSFContext* bsf = nullptr;
    AVPacket* packet = nullptr;
    MppCtx ctx = nullptr;
    MppApi* api = nullptr;
    MppBufferGroup group = nullptr;
    MppFrame frame = nullptr;
    MppPacket pending = nullptr;
    SwsContext* sws = nullptr;
    cv::Mat chroma[2];
    bool demux_eof = false, sent_eos = false, drained = false;
    int64_t count = 0;
    double rate = 0;

    ~Impl() {
        if (frame) mpp_frame_deinit(&frame);
        if (pending) mpp_packet_deinit(&pending);
        if (ctx) mpp_destroy(ctx);
        if (group) mpp_buffer_group_put(group);
        av_packet_free(&packet);
        av_bsf_free(&bsf);
        avformat_close_input(&format);
        sws_freeContext(sws);
    }

    void open(const std::string& path) {
        check(avformat_open_input(&format, path.c_str(), nullptr, nullptr), "open MP4");
        check(avformat_find_stream_info(format, nullptr), "read stream info");
        const int idx = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        check(idx, "find video stream");
        stream = format->streams[idx];
        auto* p = stream->codecpar;
        if (p->codec_id != AV_CODEC_ID_H264 || p->format != AV_PIX_FMT_YUV420P ||
            p->color_range == AVCOL_RANGE_JPEG || p->width <= 0 || p->height <= 0 ||
            ((p->width | p->height) & 1) ||
            (p->field_order != AV_FIELD_UNKNOWN && p->field_order != AV_FIELD_PROGRESSIVE))
            throw std::runtime_error("MPP requires progressive 8-bit limited-range H.264 4:2:0");
        rate = av_q2d(av_guess_frame_rate(format, stream, nullptr));
        auto* filter = av_bsf_get_by_name("h264_mp4toannexb");
        if (!filter) throw std::runtime_error("h264_mp4toannexb unavailable");
        check(av_bsf_alloc(filter, &bsf), "allocate BSF");
        check(avcodec_parameters_copy(bsf->par_in, p), "copy AVC parameters");
        bsf->time_base_in = stream->time_base;
        check(av_bsf_init(bsf), "init BSF");
        packet = av_packet_alloc();
        if (!packet) throw std::bad_alloc();
        check(mpp_create(&ctx, &api), "mpp_create");
        check(mpp_init(ctx, MPP_CTX_DEC, MPP_VIDEO_CodingAVC), "mpp_init AVC");
        const auto type = static_cast<MppBufferType>(MPP_BUFFER_TYPE_DRM | MPP_BUFFER_FLAGS_CACHABLE);
        check(mpp_buffer_group_get_internal(&group, type), "MPP cached DRM group");
        check(api->control(ctx, MPP_DEC_SET_EXT_BUF_GROUP, group), "MPP buffer group");
    }

    // AVPacket 在队列满时保留，直到 MPP 成功接收。不能丢弃重试中的包。
    void prepare() {
        av_packet_unref(packet);
        for (;;) {
            int ret = av_bsf_receive_packet(bsf, packet);
            if (ret == AVERROR_EOF) {
                check(mpp_packet_init(&pending, nullptr, 0), "MPP EOS packet");
                mpp_packet_set_eos(pending);
                return;
            }
            if (ret != AVERROR(EAGAIN)) {
                check(ret, "BSF receive");
                check(mpp_packet_init(&pending, packet->data, packet->size), "MPP input packet");
                mpp_packet_set_pts(pending, packet->pts);
                return;
            }
            if (demux_eof) throw std::runtime_error("BSF requested input after EOF");
            do {
                av_packet_unref(packet);
                ret = av_read_frame(format, packet);
                if (ret == AVERROR_EOF) {
                    demux_eof = true;
                    break;
                }
                check(ret, "read AVC packet");
            } while (packet->stream_index != stream->index);
            check(av_bsf_send_packet(bsf, demux_eof ? nullptr : packet), "BSF send");
        }
    }

    bool next() {
        if (frame) mpp_frame_deinit(&frame);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (!drained) {
            if (std::chrono::steady_clock::now() > deadline)
                throw std::runtime_error("MPP frame timeout");
            int ret = api->decode_get_frame(ctx, &frame);
            if (ret != MPP_ERR_TIMEOUT) check(ret, "MPP receive");
            if (frame) {
                if (mpp_frame_get_info_change(frame)) {
                    check(api->control(ctx, MPP_DEC_SET_INFO_CHANGE_READY, nullptr), "MPP info change");
                    mpp_frame_deinit(&frame);
                    continue;
                }
                drained = mpp_frame_get_eos(frame);
                if (drained && !mpp_frame_get_buffer(frame)) break;
                if (!mpp_frame_get_buffer(frame) || mpp_frame_get_errinfo(frame) ||
                    mpp_frame_get_discard(frame)) throw std::runtime_error("invalid MPP frame");
                ++count;
                return true;
            }
            if (!sent_eos) {
                if (!pending) prepare();
                const bool eos = mpp_packet_get_eos(pending);
                ret = api->decode_put_packet(ctx, pending);
                if (ret == MPP_OK) {
                    sent_eos = eos;
                    mpp_packet_deinit(&pending);
                    continue;
                }
                if (ret != MPP_ERR_BUFFER_FULL && ret != MPP_ERR_TIMEOUT && ret != MPP_NOK)
                    check(ret, "MPP submit");
            }
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
        if (!count || (stream->nb_frames > 0 && count != stream->nb_frames))
            throw std::runtime_error("MPP frame count mismatch: " + std::to_string(count));
        return false;
    }
};

MppVideo::MppVideo(const std::string& path) : impl_(std::make_unique<Impl>()) { impl_->open(path); }
MppVideo::~MppVideo() = default;
int MppVideo::width() const { return impl_->stream->codecpar->width; }
int MppVideo::height() const { return impl_->stream->codecpar->height; }
int MppVideo::frames() const { return static_cast<int>(impl_->stream->nb_frames); }
double MppVideo::fps() const { return impl_->rate; }
bool MppVideo::read() { return impl_->next(); }

void MppVideo::rewind() {
    auto& d = *impl_;
    if (!d.drained) throw std::logic_error("rewind before MPP drained");
    if (d.frame) mpp_frame_deinit(&d.frame);
    check(d.api->reset(d.ctx), "MPP reset");
    const auto start = d.stream->start_time;
    check(av_seek_frame(d.format, d.stream->index, start == AV_NOPTS_VALUE ? 0 : start,
                        AVSEEK_FLAG_BACKWARD), "seek first frame");
    av_bsf_flush(d.bsf);
    d.demux_eof = d.sent_eos = d.drained = false;
    d.count = 0;
}

Nv12View MppVideo::view() const {
    auto f = impl_->frame;
    if (!f || mpp_frame_get_fmt(f) != MPP_FMT_YUV420SP || !mpp_frame_get_buffer(f))
        throw std::runtime_error("expected linear MPP NV12");
    const int w = mpp_frame_get_width(f), h = mpp_frame_get_height(f);
    const int stride = mpp_frame_get_hor_stride(f), rows = mpp_frame_get_ver_stride(f);
    auto buffer = mpp_frame_get_buffer(f);
    const int fd = mpp_buffer_get_fd(buffer);
    if (w != width() || h != height() || stride < w || rows < h || fd < 0 ||
        size_t(stride)*rows*3/2 > mpp_buffer_get_size(buffer))
        throw std::runtime_error("invalid or changed MPP geometry");
    return {fd, w, h, stride, rows};
}

void MppVideo::to_bgr(cv::Mat& dst) {
    const auto v = view();
    auto& d = *impl_;
    auto y = static_cast<const uint8_t*>(mpp_buffer_get_ptr(mpp_frame_get_buffer(d.frame)));
    if (!y) throw std::runtime_error("MPP buffer mapping failed");
    // 此板 libswscale 的 NV12 路径比 planar 慢。拆开 UV 后走与原看板相同的转换。
    cv::Mat uv(v.height/2, v.width/2, CV_8UC2,
               const_cast<uint8_t*>(y) + size_t(v.stride)*v.rows, v.stride);
    for (auto& plane : d.chroma) plane.create(uv.size(), CV_8U);
    const uint8_t* src[4] = {y, d.chroma[0].data, d.chroma[1].data};
    const int pitch[4] = {v.stride, int(d.chroma[0].step), int(d.chroma[1].step)};
    dst.create(v.height, v.width, CV_8UC3);
    uint8_t* out[4] = {dst.data};
    const int step[4] = {int(dst.step)};
    d.sws = sws_getCachedContext(d.sws, v.width, v.height, AV_PIX_FMT_YUV420P,
                                  v.width, v.height, AV_PIX_FMT_BGR24, SWS_BICUBIC, nullptr, nullptr, nullptr);
    if (!d.sws) throw std::runtime_error("cannot create NV12 converter");
    sync_read(v.fd, true);
    try {
        cv::split(uv, d.chroma);
    } catch (...) {
        sync_read(v.fd, false);
        throw;
    }
    const int n = sws_scale(d.sws, src, pitch, 0, v.height, out, step);
    sync_read(v.fd, false);
    if (n != v.height) throw std::runtime_error("incomplete NV12 conversion");
}

}  // namespace edgevision::dashboard
