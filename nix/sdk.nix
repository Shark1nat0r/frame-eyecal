{
  runCommand,
  curl,
  cacert,
}:

# Fetch once using the upstream per-file pins. The build rechecks them offline.
runCommand "frame-eyecal-sdk"
  {
    nativeBuildInputs = [
      curl
      cacert
    ];
    outputHashMode = "recursive";
    outputHashAlgo = "sha256";
    outputHash = "sha256-l4CUENavDNCRo8IjWWlvML42+7OEee4/oqu2VIY2hX0=";
  }
  ''
    cp -r ${../tools} tools
    sh tools/openvr-sdk.sh
    sh tools/nlohmann-json.sh
    mv build "$out"
  ''
