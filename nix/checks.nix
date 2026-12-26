{
  pkgs,
  src,
  sdk,
  package,
}:
{
  unit =
    pkgs.runCommandCC "frame-eyecal-unit-tests"
      {
        buildInputs = [
          pkgs.freetype
          pkgs.libpng
        ];
        env.NIX_CFLAGS_COMPILE = "-isystem ${pkgs.lib.getDev pkgs.freetype}/include/freetype2";
      }
      ''
        set -o pipefail
        cp -r ${src} source
        cd source
        chmod u+w .
        cp -r ${sdk} build
        chmod -R u+w tools tests build
        patchShebangs tools tests
        tests/run.sh 2>&1 | tee "$out"
      '';

  archive =
    pkgs.runCommand "frame-eyecal-archive-check"
      {
        nativeBuildInputs = [
          pkgs.binutils
          pkgs.patchelf
        ];
      }
      ''
        set -o pipefail
        (cd ${package} && sha256sum -c frame-eyecal.tar.gz.sha256) > "$out"
        tar -xzf ${package}/frame-eyecal.tar.gz
        cd frame-eyecal

        test "$(cat VERSION)" = "${package.version}"
        for file in frame-eyecal frame-eyecal-tracker.sh uninstall.sh; do
          test -x "$file"
        done
        for elf in frame-eyecal frame_eyecal_shim.so; do
          readelf -h "$elf" | grep 'Machine:.*AArch64' >> "$out"
          readelf -V "$elf" > versions
          glibc=$(grep -oE 'GLIBC_[0-9.]+' versions | sort -Vu | tail -1)
          echo "$elf requires $glibc" >> "$out"
          test -n "$glibc"
          printf '%s\n' "$glibc" GLIBC_2.39 | sort -V -C
        done
        test "$(patchelf --print-interpreter frame-eyecal)" = /lib/ld-linux-aarch64.so.1
        test "$(patchelf --print-rpath frame-eyecal)" = /opt/steamvr/bin/linuxarm64
        test -z "$(patchelf --print-rpath frame_eyecal_shim.so)"
        patchelf --print-needed frame-eyecal | grep -Fx libopenxr_loader.so >> "$out"
        cat "$out"
      '';
}
