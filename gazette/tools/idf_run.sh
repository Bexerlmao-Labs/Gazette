#!/bin/bash
# Helper: run idf.py inside the MSYS shell used by pi (bypassing MSYSTEM check)
export IDF_PATH="D:/espRepository/esp-idf"
export IDF_PYTHON_ENV_PATH="C:/Users/xuluh/.espressif/python_env/idf6.1_py3.11_env"
export IDF_TOOLS_PATH="C:/Users/xuluh/.espressif"
export ESP_IDF_VERSION="6.1.0"
export PYTHONUTF8=1
TOOLCHAIN="/c/Users/xuluh/.espressif/tools"
export PATH="$IDF_PYTHON_ENV_PATH/Scripts:$TOOLCHAIN/xtensa-esp-elf/esp-15.2.0_20251204/xtensa-esp-elf/bin:$TOOLCHAIN/ninja/1.12.1:$TOOLCHAIN/cmake/4.0.3/bin:$TOOLCHAIN/ccache/4.12.1:$PATH"
# 跟随脚本所在位置，定位到 gazette 项目根目录
cd "$(cd "$(dirname "$0")/.." && pwd)" || exit 1
"$IDF_PYTHON_ENV_PATH/Scripts/python.exe" -c "
import os, sys
os.environ.pop('MSYSTEM', None)
sys.path.insert(0, r'D:/espRepository/esp-idf/tools')
sys.argv = ['idf.py'] + sys.argv[1:]
import runpy
runpy.run_path(r'D:/espRepository/esp-idf/tools/idf.py', run_name='__main__')
" "$@"
