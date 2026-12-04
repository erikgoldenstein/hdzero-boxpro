{
  description = "HDZero BoxPro firmware & emulator build environment (NixOS)";

  inputs = {
    nixpkgs.url = "nixpkgs";
  };

  outputs = { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; };

      # Bootlin armv7-eabihf musl cross-toolchain matching setup.sh,
      # relocated into the Nix store with host x86_64 binaries auto-patchelf'd
      # (leaving the ARM target sysroot untouched).
      bootlinToolchain = pkgs.stdenv.mkDerivation {
        pname = "bootlin-armv7-eabihf-musl-toolchain";
        version = "2018.02-2";

        src = pkgs.fetchurl {
          url = "https://toolchains.bootlin.com/downloads/releases/toolchains/armv7-eabihf/tarballs/armv7-eabihf--musl--stable-2018.02-2.tar.bz2";
          hash = "sha256-/Plr8WTBAyhcssvk+iX3COitss85tXZxfE1ClVp0QGA=";
        };

        nativeBuildInputs = [
          pkgs.autoPatchelfHook
          pkgs.file
        ];

        buildInputs = [
          pkgs.glibc
          pkgs.stdenv.cc.cc.lib
          pkgs.zlib
          pkgs.ncurses5
          pkgs.expat
        ];

        dontConfigure = true;
        dontBuild = true;
        dontStrip = true;
        dontCheckForBrokenSymlinks = true;
        # Patch only host x86_64 binaries in postFixup, never the ARM musl sysroot.
        dontAutoPatchelf = true;

        installPhase = ''
          runHook preInstall
          mkdir -p "$out"
          cp -a . "$out/"
          chmod -R u+w "$out"
          (cd "$out" && sh ./relocate-sdk.sh)
          runHook postInstall
        '';

        postFixup = ''
          autoPatchelf \
            "$out/bin" \
            "$out/lib" \
            "$out/libexec" \
            "$out/arm-buildroot-linux-musleabihf/bin"
        '';
      };
    in
    {
      packages.${system} = {
        toolchain = bootlinToolchain;
      };

      devShells.${system}.default = pkgs.mkShell {
        name = "hdzero-boxpro-dev";

        packages = [
          # Build tools
          pkgs.cmake
          pkgs.gnumake
          pkgs.ninja
          pkgs.pkg-config
          pkgs.binutils
          pkgs.git
          pkgs.gawk
          pkgs.gnutar
          pkgs.bzip2
          pkgs.wget
          pkgs.coreutils

          # Native JFFS2 image builder for mkapp/mkapp_ota.sh
          pkgs.mtdutils

          # Host SDL2 emulator dependencies
          pkgs.SDL2
          pkgs.SDL2.dev
          pkgs.libxcrypt

          # Cross-compilation toolchain (Bootlin armv7-eabihf musl)
          bootlinToolchain
        ];

        # Picked up by setup.sh and mkapp/mkapp_ota.sh
        HDZ_TOOLCHAIN = "${bootlinToolchain}";
        HDZ_TOOLCHAIN_FILE = "${bootlinToolchain}/share/buildroot/toolchainfile.cmake";
        MKFS_JFFS2 = "${pkgs.mtdutils}/bin/mkfs.jffs2";
        MD5SUM = "${pkgs.coreutils}/bin/md5sum";

        # Allows CMake 4.x to configure older lib/* CMakeLists.txt files cleanly.
        CMAKE_POLICY_VERSION_MINIMUM = "3.5";

        shellHook = ''
          echo "HDZero BoxPro Nix devShell ready."
          echo "  Firmware build: ./setup.sh && make -C build -j\$(nproc)"
          echo "  Emulator build: cmake -B build_emu -DEMULATOR_BUILD=ON -DCMAKE_BUILD_TYPE=Debug && make -C build_emu -j\$(nproc)"
        '';
      };
    };
}
