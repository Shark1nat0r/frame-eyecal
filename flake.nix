{
  description = "Build and test Frame-EyeCal for Steam Frame";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs =
    { self, nixpkgs }:
    let
      eachSystem = nixpkgs.lib.genAttrs [
        "x86_64-linux"
        "aarch64-linux"
      ];
      sdk = system: nixpkgs.legacyPackages.${system}.callPackage ./nix/sdk.nix { };
    in
    {
      packages = eachSystem (
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          arm = if pkgs.stdenv.hostPlatform.isAarch64 then pkgs else pkgs.pkgsCross.aarch64-multiplatform;
        in
        {
          default = arm.callPackage ./nix/package.nix {
            src = self;
            version = self.shortRev or "dev";
            sdk = sdk system;
          };
        }
      );

      checks = eachSystem (
        system:
        import ./nix/checks.nix {
          pkgs = nixpkgs.legacyPackages.${system};
          src = self;
          sdk = sdk system;
          package = self.packages.${system}.default;
        }
      );

      formatter = eachSystem (system: nixpkgs.legacyPackages.${system}.nixfmt);
    };
}
