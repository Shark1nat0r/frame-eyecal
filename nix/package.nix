{
  lib,
  stdenv,
  freetype,
  libpng,
  openxr-loader,
  vulkan-headers,
  vulkan-loader,
  patchelf,
  qemu-user,
  src,
  version,
  sdk,
}:
let
  cross = stdenv.buildPlatform != stdenv.hostPlatform;
  # The C shim tests use libubsan, which needs the target C++ runtime.
  runtime = lib.makeLibraryPath [ stdenv.cc.cc.lib ];
in
stdenv.mkDerivation {
  pname = "frame-eyecal";
  inherit src version;

  strictDeps = true;
  nativeBuildInputs = [ patchelf ] ++ lib.optional cross qemu-user;
  buildInputs = [
    freetype
    libpng
    openxr-loader
    vulkan-headers
    vulkan-loader
  ];

  env = {
    OPENXR_LOADER = "${lib.getLib openxr-loader}/lib/libopenxr_loader.so.1";
    NIX_CFLAGS_COMPILE = "-isystem ${lib.getDev freetype}/include/freetype2";
  }
  // (
    if cross then
      {
        QEMU_AARCH64 = "qemu-aarch64";
        QEMU_SET_ENV = "LD_LIBRARY_PATH=${runtime}";
      }
    else
      {
        LD_LIBRARY_PATH = runtime;
      }
  );

  postPatch = ''
    patchShebangs --build tools shim/build.sh shim/test/run.sh compile.sh dist.sh
    cp -r ${sdk} build
    chmod -R u+w build
  '';

  buildPhase = ''
    runHook preBuild
    ./compile.sh
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    # SteamOS uses its own loader and SteamVR libraries outside the Nix store.
    patchelf --set-interpreter /lib/ld-linux-aarch64.so.1 \
      --set-rpath /opt/steamvr/bin/linuxarm64 build/frame-eyecal
    # Clear the string before dropping the tag to avoid retaining store paths.
    patchelf --set-rpath "" build/frame_eyecal_shim.so
    patchelf --remove-rpath build/frame_eyecal_shim.so
    if grep -aq /nix/store/ build/frame-eyecal build/frame_eyecal_shim.so; then
      echo "SteamOS binaries still contain Nix store paths" >&2
      exit 1
    fi
    export TAR_OPTIONS="--sort=name --owner=0 --group=0 --mtime=@$SOURCE_DATE_EPOCH"
    ./dist.sh "$version"
    install -Dm644 -t "$out" dist/frame-eyecal.tar.gz{,.sha256}
    runHook postInstall
  '';
}
