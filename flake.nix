{
  description = "Build and test Frame-EyeCal for Steam Frame";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      eachSystem = lib.genAttrs [
        "x86_64-linux"
        "aarch64-linux"
      ];
      # Keep the existing per-file pins and recheck them in the offline builds.
      sdk =
        pkgs:
        pkgs.runCommand "frame-eyecal-sdk"
          {
            nativeBuildInputs = [
              pkgs.curl
              pkgs.cacert
            ];
            outputHashMode = "recursive";
            outputHash = "sha256-l4CUENavDNCRo8IjWWlvML42+7OEee4/oqu2VIY2hX0=";
          }
          ''
            cp -r ${./tools} tools
            sh tools/openvr-sdk.sh
            sh tools/nlohmann-json.sh
            mv build "$out"
          '';
      common = pkgs: {
        src = self;
        postPatch = ''
          patchShebangs --build tools tests shim/build.sh shim/test/run.sh compile.sh dist.sh
          cp -r ${sdk pkgs} build
          chmod -R u+w build
        '';
      };
    in
    {
      packages = eachSystem (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          native = system == "aarch64-linux";
          arm = if native then pkgs else pkgs.pkgsCross.aarch64-multiplatform;
        in
        {
          default = arm.stdenv.mkDerivation (
            common pkgs
            // {
              name = "frame-eyecal";
              nativeBuildInputs = [ pkgs.patchelf ] ++ lib.optional (!native) pkgs.qemu-user;
              buildInputs = with arm; [
                freetype
                libpng
                openxr-loader
                vulkan-headers
                vulkan-loader
              ];
              strictDeps = true;
              buildPhase = ''
                mkdir -p "$TMPDIR/bin"
                ln -s "$(command -v "$CC")" "$TMPDIR/bin/gcc"
                ln -s "$(command -v "$CXX")" "$TMPDIR/bin/g++"
                export PATH="$TMPDIR/bin:$PATH"
                export OPENXR_LOADER=${lib.getLib arm.openxr-loader}/lib/libopenxr_loader.so.1
                export NIX_CFLAGS_COMPILE="-isystem ${lib.getDev arm.freetype}/include/freetype2 $NIX_CFLAGS_COMPILE"
                # libubsan needs the target C++ runtime in the C shim tests.
                ${
                  if native then
                    ''
                      export LD_LIBRARY_PATH=${arm.stdenv.cc.cc.lib}/lib
                    ''
                  else
                    ''
                      export QEMU_AARCH64=qemu-aarch64
                      export QEMU_SET_ENV=LD_LIBRARY_PATH=${arm.stdenv.cc.cc.lib}/lib
                    ''
                }
                ./compile.sh
              '';
              installPhase = ''
                # The archive runs on SteamOS, outside the Nix store.
                patchelf --set-interpreter /lib/ld-linux-aarch64.so.1 \
                  --set-rpath /opt/steamvr/bin/linuxarm64 build/frame-eyecal
                patchelf --set-rpath "" build/frame_eyecal_shim.so
                patchelf --remove-rpath build/frame_eyecal_shim.so
                if grep -aq /nix/store/ build/frame-eyecal build/frame_eyecal_shim.so; then
                  echo "SteamOS binaries still contain Nix store paths" >&2
                  exit 1
                fi
                export TAR_OPTIONS="--sort=name --owner=0 --group=0 --mtime=@$SOURCE_DATE_EPOCH"
                ./dist.sh "${self.shortRev or "dev"}"
                mkdir -p "$out"
                cp dist/frame-eyecal.tar.gz* "$out/"
              '';
            }
          );
        }
      );
      checks = eachSystem (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in
        {
          inherit (self.packages.${system}) default;
          unit = pkgs.stdenv.mkDerivation (
            common pkgs
            // {
              name = "frame-eyecal-tests";
              buildInputs = [
                pkgs.freetype
                pkgs.libpng
              ];
              buildPhase = ''
                export NIX_CFLAGS_COMPILE="-isystem ${lib.getDev pkgs.freetype}/include/freetype2 $NIX_CFLAGS_COMPILE"
                tests/run.sh
              '';
              installPhase = "touch $out";
            }
          );
        }
      );
    };
}
