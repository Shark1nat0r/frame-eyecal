# Cross-compiles for arm64 at native speed; only the arm64 tests run under qemu. Same GCC and glibc as CI (native arm64).
FROM docker.io/library/ubuntu:24.04
COPY build-deps.txt /tmp/
COPY tools/cross-image.sh /tmp/
RUN /tmp/cross-image.sh /tmp/build-deps.txt
