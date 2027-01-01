#!/usr/bin/env bash
source ./lib.sh

compile() {
  log "compiling"
  make -j4
}

main() {
  compile
}

main "$@"
