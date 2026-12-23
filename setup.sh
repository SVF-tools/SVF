#!/usr/bin/env bash

echo "Setting up environment for SVF"


#########
# export SVF_DIR, LLVM_DIR and Z3_DIR
# Please change LLVM_DIR and Z3_DIR if they are different
########

# in a local installation $SVF_DIR is the directory containing setup.sh
SVF_DIR="$(cd -- "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1; pwd -P)"
export SVF_DIR
echo "SVF_DIR=$SVF_DIR"

function set_llvm {
    # LLVM_DIR already set
    [[ -n "$LLVM_DIR" ]] && return 0

    # use local download directory
    for d in "$SVF_DIR"/llvm-*.obj; do
        if [[ -d "$d" ]]; then
            LLVM_DIR="$d"
            return 0
        fi
    done

    # ... otherwise don't set LLVM_DIR
    return 1
}

if set_llvm; then
    export LLVM_DIR
    echo "LLVM_DIR=$LLVM_DIR"
else
    echo "- LLVM_DIR not set, probably system-wide installation"
fi


function set_z3 {
    # Z3_DIR already set
    [[ -n "$Z3_DIR" ]] && return 0

    # use local download directory
    Z3_DIR="$SVF_DIR/z3.obj"
    [[ -d "$Z3_DIR" ]] && return 0

    # ... otherwise don't set Z3_DIR
    return 1
}

if set_z3; then
    export Z3_DIR
    echo "Z3_DIR=$Z3_DIR"
else
    echo "- Z3_DIR not set, probably system-wide installation"
fi


function set_lagraph {
    [[ -n "$LAGRAPH_ROOT" ]] && return 0
    LAGRAPH_ROOT="$SVF_DIR/lagraph-1.2.1-449d4532-graphblas-10.5.4-6354c96a-ubuntu24.04-x86_64.obj"
    [[ -d "$LAGRAPH_ROOT" ]] && return 0
    unset LAGRAPH_ROOT
    return 1
}

#########
#export PATH FOR SVF and LLVM executables
#########
case "$1" in
    [Dd]ebug)
        PTAOBJTY='Debug'
        ;;
    [Mm]in[Ss]ize[Rr]el)
        PTAOBJTY='MinSizeRel'
        ;;
    *)
        PTAOBJTY='Release'
        ;;
esac

Build="${PTAOBJTY}-build"

if [[ "$(uname -s)" == MINGW* || "$(uname -s)" == MSYS* || "$(uname -s)" == CYGWIN* || "$(uname -s)" == Windows_NT ]]; then
    # On Windows, DLLs must be in the PATH (LD_LIBRARY_PATH is ignored)
    export PATH=$LLVM_DIR/bin:$Z3_DIR/bin:$SVF_DIR/$Build/bin:$PATH
else
    if [[ -f "$SVF_DIR/$Build/include/Util/config.h" ]] &&
       grep -q '^#define SVF_ENABLE_MATRIX_CFL 1$' "$SVF_DIR/$Build/include/Util/config.h" &&
       set_lagraph; then
        export LAGRAPH_ROOT
        export LD_LIBRARY_PATH="$LAGRAPH_ROOT/lib:${LD_LIBRARY_PATH:-}"
        export DYLD_LIBRARY_PATH="$LAGRAPH_ROOT/lib:${DYLD_LIBRARY_PATH:-}"
        echo "LAGRAPH_ROOT=$LAGRAPH_ROOT"
    fi

    # Add LLVM & Z3 to $PATH and $LD_LIBRARY_PATH (prepend so that selected instances will be used first)
    export PATH=$LLVM_DIR/bin:$Z3_DIR/bin:$PATH
    export LD_LIBRARY_PATH=$LLVM_DIR/lib:$Z3_DIR/bin:$LD_LIBRARY_PATH
    export DYLD_LIBRARY_PATH=$LLVM_DIR/lib:$Z3_DIR/bin:$DYLD_LIBRARY_PATH

    # Add compiled SVF binaries dir to $PATH
    export PATH=$SVF_DIR/$Build/bin:$PATH

    # Add compiled library directories to $LD_LIBRARY_PATH
    export LD_LIBRARY_PATH=$SVF_DIR/$Build/svf:$SVF_DIR/$Build/svf-llvm:$LD_LIBRARY_PATH
fi

echo "Added SVF, LLVM, Z3, and the LAGraph SDK to each of \$PATH, \$LD_LIBRARY_PATH, and \$DYLD_LIBRARY_PATH."
