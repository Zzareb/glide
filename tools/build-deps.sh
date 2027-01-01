#!/bin/bash
# Fetches and builds everything ./build.sh needs.  usage: tools/build-deps.sh DIR [arm|host|both]     then: DEPS=DIR ./build.sh kobo
# Needs git, make, cmake, gcc/g++, python3 with venv.  The ARM compiler is zig, installed from PyPI into DIR/venv.
set -e
H=$(cd "$(dirname "$0")/.." && pwd); mkdir -p "$1"; D=$(cd "$1" && pwd); WHAT=${2:-both}; cd "$D"; mkdir -p src
get() { # dir url commit
  [ -d "src/$1/.git" ] && return
  git init -q "src/$1"; git -C "src/$1" fetch -q --depth 1 "$2" "$3"; git -C "src/$1" checkout -q FETCH_HEAD
}
get mupdf https://github.com/ArtifexSoftware/mupdf.git 7f219ad862f17bb33eb1f4f716a8c03c1b588d9e
get FBInk https://github.com/NiLuJe/FBInk.git c5235d1ba7d6b939924cca2508ec91f2e15eec03
get libarchive https://github.com/libarchive/libarchive.git b439d586f53911c84be5e380445a8a259e19114c
if [ ! -e src/mupdf/.glide ]; then
  git -C src/mupdf remote add origin https://github.com/ArtifexSoftware/mupdf.git 2>/dev/null || true
  for m in brotli cmark-gfm extract freetype gumbo-parser harfbuzz jbig2dec lcms2 libjpeg mujs openjpeg zlib; do git -C src/mupdf submodule update -q --init --depth 1 thirdparty/$m; done
  git -C src/mupdf apply "$H"/patches/*.patch; touch src/mupdf/.glide
fi
cp -r "$H/tools/shim" .
[ -d venv ] || { python3 -m venv venv; venv/bin/pip install -q ziglang==0.17.1; }
printf '#!/bin/sh\nexec %s -m ziglang cc -target arm-linux-musleabihf -mcpu=cortex_a9 "$@"\n' "$D/venv/bin/python" >zcc
printf '#!/bin/sh\nexec %s -m ziglang c++ -target arm-linux-musleabihf -mcpu=cortex_a9 "$@"\n' "$D/venv/bin/python" >zcxx
printf '#!/bin/sh\nexec %s -m ziglang ar "$@"\n' "$D/venv/bin/python" >zar
printf '#!/bin/sh\nexec %s -m ziglang ranlib "$@"\n' "$D/venv/bin/python" >zranlib
chmod +x zcc zcxx zar zranlib
LA="-DENABLE_TEST=OFF -DENABLE_TAR=OFF -DENABLE_CPIO=OFF -DENABLE_CAT=OFF -DENABLE_UNZIP=OFF -DENABLE_OPENSSL=OFF -DENABLE_LZMA=OFF -DENABLE_ZSTD=OFF -DENABLE_LZ4=OFF -DENABLE_LIBB2=OFF -DENABLE_BZip2=OFF -DENABLE_LIBXML2=OFF -DENABLE_EXPAT=OFF -DENABLE_ICONV=OFF -DENABLE_ACL=OFF -DENABLE_XATTR=OFF -DENABLE_ZLIB=OFF -DENABLE_NETTLE=OFF -DENABLE_PCREPOSIX=OFF -DENABLE_PCRE2POSIX=OFF -DBUILD_SHARED_LIBS=OFF -DCMAKE_BUILD_TYPE=Release -DENABLE_WERROR=OFF"
X="-DFZ_ENABLE_JS=0 -DFZ_ENABLE_BARCODE=0 -DFZ_ENABLE_OCR_OUTPUT=0 -DFZ_ENABLE_ODT_OUTPUT=0 -DFZ_ENABLE_DOCX_OUTPUT=0 -DTOFU_CJK_EXT -DTOFU_HISTORIC -DFZ_ENABLE_ICC=0 -DHAVE_LIBARCHIVE -I$D/src/libarchive/libarchive"
COM="build=release HAVE_X11=no HAVE_GLUT=no HAVE_CURL=no USE_LIBARCHIVE=no barcode=no tesseract=no"
if [ "$WHAT" != arm ]; then
  cmake -S src/libarchive -B la-host $LA >/dev/null; make -C la-host -j"$(nproc)" archive_static >/dev/null
  [ -d mupdf-host ] || cp -r src/mupdf mupdf-host
  make -C mupdf-host -j"$(nproc)" $COM XCFLAGS="$X" libs >host.log 2>&1
fi
if [ "$WHAT" != host ]; then
  cmake -S src/libarchive -B la-arm $LA -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_C_COMPILER="$D/zcc" -DCMAKE_AR="$D/zar" -DCMAKE_RANLIB="$D/zranlib" >/dev/null; make -C la-arm -j"$(nproc)" archive_static >/dev/null
  make -C src/mupdf -j"$(nproc)" OS=kobo HAVE_OBJCOPY=no CC="$D/zcc" CXX="$D/zcxx" LD="$D/zcc" AR="$D/zar" RANLIB="$D/zranlib" $COM XCFLAGS="$X" libs >arm.log 2>&1
fi
echo "done: $D"
