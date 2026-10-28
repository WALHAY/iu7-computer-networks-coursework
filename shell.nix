{ pkgs ? import <nixpkgs> {} }:

pkgs.mkShell {
  packages = with pkgs; [
    gcc
    gnumake
    python3
    curl
    git
    strace
    wrk
  ];

  shellHook = ''
    echo "C17 HTTP server: make -C code; make -C code test"
  '';
}
