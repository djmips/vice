set -e
true
cd /e/tools/vice-build-cov && [ -f Makefile ] || /e/tools/vice-src/vice/configure --enable-gtk3ui --disable-arch --disable-pdf-docs --with-png --without-residfp --disable-cpuhistory > configure.log 2>&1
cd /e/tools/vice-build-cov && make -j8 > make.log 2>&1
ls -la /e/tools/vice-build-cov/src/x64sc.exe
