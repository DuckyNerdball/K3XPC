#!/bin/sh
# get_toolchain.sh: downloads, verifies and trims K3XPC's toolchain into build/toolchain (build/downloads keeps the downloads).
#   LLVM 19.1.5 for Windows (github.com/llvm/llvm-project, Apache 2.0 with LLVM exception): checked against its GPG signature with the
#     LLVM release keys (releases.llvm.org/release-keys.asc); only clang-cl, lld-link, clang's headers and the licence are kept.
cd "$(dirname "$0")/../.." || exit 1; mkdir -p build; cd build; set -e
T=clang+llvm-19.1.5-x86_64-pc-windows-msvc; U=https://github.com/llvm/llvm-project/releases/download/llvmorg-19.1.5
mkdir -p downloads; cd downloads
[ -f $T.tar.xz ] || curl -sSfL -o $T.tar.xz "$U/clang%2Bllvm-19.1.5-x86_64-pc-windows-msvc.tar.xz"
[ -f llvm.tar.xz.sig ] || curl -sSfL -o llvm.tar.xz.sig "$U/clang%2Bllvm-19.1.5-x86_64-pc-windows-msvc.tar.xz.sig"
[ -f release-keys.asc ] || curl -sSfL -o release-keys.asc https://releases.llvm.org/release-keys.asc
export GNUPGHOME="$(pwd)/gnupg"; mkdir -p "$GNUPGHOME"; chmod 700 "$GNUPGHOME"; gpg --batch --quiet --import release-keys.asc
gpg --batch --verify llvm.tar.xz.sig $T.tar.xz 2>&1 | grep -q "Good signature" || { echo "LLVM: the signature does not match"; exit 1; }
cd ..; rm -rf toolchain; mkdir -p toolchain/x toolchain/llvm/bin toolchain/llvm/lib
tar -xJf downloads/$T.tar.xz -C toolchain/x $T/bin/clang-cl.exe $T/bin/lld-link.exe $T/include/llvm/Support/LICENSE.TXT $T/lib/clang/19/include
mv toolchain/x/$T/bin/clang-cl.exe toolchain/x/$T/bin/lld-link.exe toolchain/llvm/bin/; mv toolchain/x/$T/lib/clang toolchain/llvm/lib/
mv toolchain/x/$T/include/llvm/Support/LICENSE.TXT toolchain/llvm/LICENSE.TXT; rm -rf toolchain/x
echo "toolchain ready: $(toolchain/llvm/bin/clang-cl.exe --version | head -1)"
