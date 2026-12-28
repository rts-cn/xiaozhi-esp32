#!/bin/sh
# 编译 / 烧录 / 上传 xiaozhi-esp32 固件
#
# 用法:
#   ./flash.sh badge                       # 编译 + 烧录 FoloToy AI Passport（自动挑串口）
#   ./flash.sh 1.75 --erase                # 烧录前整片擦除（会丢失配网/激活信息）
#   ./flash.sh badge --build-only          # 只编译，不烧录
#   ./flash.sh badge --port /dev/cu.usbmodem101
#   ./flash.sh badge --lang en-US
#   ./flash.sh supported                   # 编译并上传已实测的板型
#   ./flash.sh supported --build-only      # 只编译（产物在 dist/），不上传
#   ./flash.sh upload                      # 上传当前/指定板型的固件
#   ./flash.sh upload --all --full         # 上传 dist/ 里所有板型（含整片镜像）
#   ./flash.sh upload badge 1.75           # 上传指定板型
#   ./flash.sh upload --dest root@host:/path/ --dry-run
#
# 支持的板型: badge | 1.75 | 1.43c | 1.54 | 2.8 | cherry-ai-dd | mosaico | cherryai | cherryai-2e | cherryai-22 | cherry-y2 | taiji-pi-s3-pdm | taiji-pi-s3-std | zhengchen-1.54tft-wifi | moji
# 上传产物: dist/xiaozhi-<板型>-<版本>.bin（应用/OTA 镜像）
#           dist/xiaozhi-<板型>-<版本>-merged.bin（整片镜像，仅 --full）
# 参数: --port PORT | --erase | --build-only | --lang LOCALE
#       --all | --full | --dest HOST:PATH | --dry-run

set -e

REPO_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BUILD_DIR="$REPO_DIR/build"
DIST_DIR="$REPO_DIR/dist"
STAMP_FILE="$BUILD_DIR/.build-name"

# "supported" 子命令覆盖的板型简称：已经在这台机器上实测过的板型。
# 可用 FLASH_SUPPORTED 覆盖，例如 FLASH_SUPPORTED="badge 1.75"。
SUPPORTED=${FLASH_SUPPORTED:-"badge 1.75 1.43c 1.54 2.8 cherry-ai-dd cherry-y2"}

LANG_CODE=zh-CN
PORT=
DO_ERASE=0
BUILD_ONLY=0
CMD=flash
DEST=root@rts.cn:/var/www/xswitch/download/xiaozhi
UPLOAD_ALL=0
UPLOAD_FULL=0
DRY_RUN=0
KEYS=

usage() {
    sed -n '2,21p' "$0" | sed 's/^# \{0,1\}//'
}

# 板型简称 -> build.py 的板型路径 / 构建名
resolve_board() {
    case "$1" in
        badge|ai-passport|passport|folotoy/ai-passport)
            BOARD="folotoy/ai-passport"; NAME="ai-passport" ;;
        1.75|esp32-s3-touch-amoled-1.75)
            BOARD="waveshare/esp32-s3-touch-amoled-1.75"
            NAME="esp32-s3-touch-amoled-1.75" ;;
        1.43c|esp32-s3-touch-amoled-1.43c)
            BOARD="waveshare/esp32-s3-touch-amoled-1.43c"
            NAME="esp32-s3-touch-amoled-1.43c" ;;
        1.54|esp32-s3-touch-lcd-1.54)
            BOARD="waveshare/esp32-s3-touch-lcd-1.54"
            NAME="esp32-s3-touch-lcd-1.54" ;;
        2.8|lcdwiki|lcdwiki-es3c28p|lcdwiki/esp32-s3-2.8-ili9341)
            BOARD="lcdwiki/esp32-s3-2.8-ili9341"
            NAME="lcdwiki-es3c28p" ;;
        cherry-ai-dd|lcd-ev)
            BOARD="cherry-ai-dd"
            NAME="cherry-ai-dd" ;;
        mosaico|esp-mosaico|espressif/esp-mosaico)
            BOARD="espressif/esp-mosaico"
            NAME="esp-mosaico" ;;
        cherryai|cherry|ai-2)
            BOARD="cherryai"
            NAME="cherryai" ;;
        cherryai-2e|cherry-2e|ai-2e)
            BOARD="cherryai-2e"
            NAME="cherryai-2e" ;;
        cherryai-22|cherry-22|ai-2-22)
            BOARD="cherryai-22"
            NAME="cherryai-22" ;;
        cherry-y2|yixing-y2|y2)
            BOARD="cherry-y2"
            NAME="cherry-y2" ;;
        taiji-pi-s3-pdm|taiji-pdm|taiji-pi-s3|taiji|taijipai)
            BOARD="taiji-pi-s3"
            NAME="taiji-pi-s3-pdm" ;;
        taiji-pi-s3-std|taiji-std)
            BOARD="taiji-pi-s3"
            NAME="taiji-pi-s3" ;;
        zhengchen-1.54tft-wifi|zhengchen-1.54wifi|zhengchen-wifi)
            BOARD="zhengchen/1.54tft-wifi"
            NAME="zhengchen-1.54tft-wifi" ;;
        moji|movecall-moji|movecall/moji-esp32s3|movecall-moji-esp32s3)
            BOARD="movecall/moji-esp32s3"
            NAME="movecall-moji-esp32s3" ;;
        *)
            return 1 ;;
    esac
    return 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --port)       PORT="$2"; shift 2 ;;
        --erase)      DO_ERASE=1; shift ;;
        --build-only) BUILD_ONLY=1; shift ;;
        --lang)       LANG_CODE="$2"; shift 2 ;;
        --dest)       DEST="$2"; shift 2 ;;
        --all)        UPLOAD_ALL=1; shift ;;
        --full)       UPLOAD_FULL=1; shift ;;
        --dry-run)    DRY_RUN=1; shift ;;
        -h|--help)    usage; exit 0 ;;
        upload)                CMD=upload; shift ;;
        supported|all)         CMD=supported; shift ;;
        -*)           echo "未知参数: $1"; usage; exit 1 ;;
        *)            KEYS="$KEYS $1"; shift ;;
    esac
done

project_version() {
    sed -n 's/^set(PROJECT_VER "\(.*\)")$/\1/p' "$REPO_DIR/CMakeLists.txt" | head -n 1
}

VERSION=$(project_version)
[ -n "$VERSION" ] || VERSION=unknown

if [ "$DRY_RUN" = 1 ]; then
    RSYNC_FLAGS="-avz --dry-run"
else
    RSYNC_FLAGS="-avz"
fi

need_idf() {
    if [ -f "$REPO_DIR/../get_idf.sh" ]; then
        . "$REPO_DIR/../get_idf.sh" >/dev/null 2>&1
    fi
    if ! command -v idf.py >/dev/null 2>&1; then
        echo "未找到 ESP-IDF 环境，请先 source <esp-idf>/export.sh" >&2
        exit 1
    fi
    PYTHON=python
    if [ -n "$IDF_PYTHON_ENV_PATH" ] && [ -x "$IDF_PYTHON_ENV_PATH/bin/python" ]; then
        PYTHON="$IDF_PYTHON_ENV_PATH/bin/python"
    fi
}

# 编译一个板型，并把产物按板型+版本归档到 dist/
build_one() {
    if ! resolve_board "$1"; then
        echo "未知板型: $1" >&2
        return 1
    fi
    need_idf
    cd "$REPO_DIR"
    case "$NAME" in
        cherryai-2e)
            echo "==> 编译 $NAME ($LANG_CODE, 唤醒词 你好小智)"
            "$PYTHON" scripts/build.py "$BOARD" --name "$NAME" --language "$LANG_CODE" \
                --wake-word nihaoxiaozhi
            ;;
        zhengchen-1.54tft-wifi)
            echo "==> 编译 $NAME ($LANG_CODE, 唤醒词 你好小智)"
            "$PYTHON" scripts/build.py "$BOARD" --name "$NAME" --language "$LANG_CODE" \
                --wake-word nihaoxiaozhi
            ;;
        *)
            echo "==> 编译 $NAME ($LANG_CODE)"
            "$PYTHON" scripts/build.py "$BOARD" --name "$NAME" --language "$LANG_CODE"
            ;;
    esac

    printf '%s\n' "$NAME" > "$STAMP_FILE"
    mkdir -p "$DIST_DIR"
    cp "$BUILD_DIR/xiaozhi.bin" "$DIST_DIR/xiaozhi-$NAME-$VERSION.bin"
    if [ -f "$BUILD_DIR/merged-binary.bin" ]; then
        cp "$BUILD_DIR/merged-binary.bin" "$DIST_DIR/xiaozhi-$NAME-$VERSION-merged.bin"
    fi
}

# 远端目录不存在时 rsync 会失败，先建好（本地目标同理）
ensure_dest() {
    [ "$DRY_RUN" = 1 ] && return 0
    case "$DEST" in
        *:*)
            ensure_host=${DEST%%:*}
            ensure_dir=${DEST#*:}
            ssh "$ensure_host" "mkdir -p '$ensure_dir'"
            ;;
        *)
            mkdir -p "$DEST"
            ;;
    esac
}

# 上传一个板型的归档产物
upload_one() {
    app="$DIST_DIR/xiaozhi-$1-$VERSION.bin"
    if [ ! -f "$app" ]; then
        echo "缺少 $app，请先编译该板型" >&2
        return 1
    fi
    rsync $RSYNC_FLAGS "$app" "$DEST/xiaozhi-$1-$VERSION.bin"
    if [ "$UPLOAD_FULL" = 1 ]; then
        full="$DIST_DIR/xiaozhi-$1-$VERSION-merged.bin"
        if [ -f "$full" ]; then
            rsync $RSYNC_FLAGS "$full" "$DEST/xiaozhi-$1-$VERSION-merged.bin"
        else
            echo "缺少 $full，跳过整片镜像" >&2
        fi
    fi
}

DEST=${DEST%/}

case "$CMD" in
supported)
    [ "$BUILD_ONLY" = 1 ] || ensure_dest
    for key in $SUPPORTED; do
        build_one "$key"
        if [ "$BUILD_ONLY" = 1 ]; then
            echo
            continue
        fi
        echo "==> 上传 $NAME $VERSION 到 $DEST/"
        upload_one "$NAME"
        echo
    done
    if [ "$BUILD_ONLY" = 1 ]; then
        echo "==> 全部编译完成，产物在 $DIST_DIR"
    else
        echo "==> 完成"
    fi
    ;;

upload)
    [ "$BUILD_ONLY" = 1 ] || ensure_dest
    if [ "$UPLOAD_ALL" = 1 ]; then
        if [ ! -d "$DIST_DIR" ]; then
            echo "没有 $DIST_DIR，请先运行 ./flash.sh all --build-only" >&2
            exit 1
        fi
        set -- "$DIST_DIR"/xiaozhi-*-"$VERSION".bin
        [ -e "$1" ] || { echo "$DIST_DIR 里没有 v$VERSION 的固件" >&2; exit 1; }
        echo "==> 上传 $DIST_DIR 中的全部板型到 $DEST/"
        for path in "$@"; do
            base=$(basename "$path")
            name=${base#xiaozhi-}
            name=${name%-"$VERSION".bin}
            upload_one "$name"
        done
        echo "==> 完成"
        exit 0
    fi

    if [ -n "$KEYS" ]; then
        for key in $KEYS; do
            if ! resolve_board "$key"; then
                echo "未知板型: $key" >&2
                exit 1
            fi
            echo "==> 上传 $NAME $VERSION 到 $DEST/"
            upload_one "$NAME"
        done
        echo "==> 完成"
        exit 0
    fi

    # 不带参数：上传上一次编译的板型
    if [ -f "$STAMP_FILE" ]; then
        NAME=$(cat "$STAMP_FILE")
    else
        echo "不知道要上传哪个板型，请写成 ./flash.sh upload badge，或先编译一次" >&2
        exit 1
    fi
    echo "==> 上传 $NAME $VERSION 到 $DEST/"
    upload_one "$NAME"
    echo "==> 完成"
    ;;

flash)
    if [ -z "$KEYS" ]; then
        usage
        exit 1
    fi
    # 烧录只处理一个板型
    set -- $KEYS
    build_one "$1"

    if [ "$BUILD_ONLY" = 1 ]; then
        echo "==> 仅编译，已跳过烧录"
        exit 0
    fi

    if [ -z "$PORT" ]; then
        for candidate in /dev/cu.usbmodem* /dev/cu.wchusbserial* /dev/cu.usbserial*; do
            if [ -e "$candidate" ]; then
                PORT="$candidate"
            fi
        done
    fi

    if [ -z "$PORT" ] || [ ! -e "$PORT" ]; then
        echo "找不到串口，请用 --port 指定，例如: $0 $1 --port /dev/cu.usbmodem101"
        exit 1
    fi

    echo "==> 串口: $PORT"
    if [ "$DO_ERASE" = 1 ]; then
        echo "==> 整片擦除（会丢失设备配网与激活信息）"
        idf.py -p "$PORT" erase-flash
    fi
    idf.py -p "$PORT" flash

    echo
    echo "==> 完成。查看日志: idf.py -p $PORT monitor   (Ctrl+] 退出)"
    ;;
esac
