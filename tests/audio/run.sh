# SRC=other audio_out.cpp to test instead
cd "$(dirname "$0")/../.."; . ./env.sh; mkdir -p build/tests_audio; clang-cl -nologo -std:c++20 -EHsc -O1 -W0 -D_CRT_SECURE_NO_WARNINGS -Iruntime/src -Iruntime/include -march=x86-64-v3 tests/audio/test.cpp ${SRC:-runtime/src/audio_out.cpp} -Fobuild/tests_audio/ -Febuild/tests_audio/test.exe || exit 1; ./build/tests_audio/test.exe
