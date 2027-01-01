# 供板端声学测试 source。与 voice-gateway.service 共用设备配置。
export VGW_MIC_DEV="${VGW_MIC_DEV:-/dev/snd/by-path/platform-fc880000.usb-usb-0:1.2:1.2}"
export VGW_SPK_DEV="${VGW_SPK_DEV:-/dev/snd/by-path/platform-es8388-sound}"
audio_card() {
    if [[ "$1" =~ ^hw:([0-9]+),0$ ]]; then
        echo "${BASH_REMATCH[1]}"
    else
        local dev
        dev=$(readlink -e "$1") || return 1
        [[ "$dev" =~ ^/dev/snd/controlC([0-9]+)$ ]] || return 1
        echo "${BASH_REMATCH[1]}"
    fi
}
mic=$(audio_card "$VGW_MIC_DEV") && spk=$(audio_card "$VGW_SPK_DEV") &&
    test -c "/dev/snd/pcmC${mic}D0c" && test -c "/dev/snd/pcmC${spk}D0p" ||
    { echo "声卡配置与实际设备不符，检查 VGW_MIC_DEV / VGW_SPK_DEV" >&2; return 1; }
