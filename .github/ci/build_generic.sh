#!/bin/bash

function get_dependencies {
    :
}

function build_nextpnr {
    mkdir build
    pushd build
    cmake .. -DARCH=generic -DWERROR=on -DBUILD_TESTS=on
    make nextpnr-generic nextpnr-generic-test -j`nproc`
    popd
}

function run_tests {
    ctest --test-dir build --output-on-failure
    export PATH=${GITHUB_WORKSPACE}/.yosys/bin:$PATH
    ( export NPNR=$(pwd)/build/nextpnr-generic && cd tests/generic/flow && ./run.sh )
}

function run_archcheck {
    pushd build
    # TODO
    ./nextpnr-generic --uarch example --test
    popd
}
