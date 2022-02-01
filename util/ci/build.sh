#! /bin/bash -e

cmake -B build -DCMAKE_BUILD_TYPE=Debug \
	-DUSE_SDL=ON \
	-DIRRLICHT_SOURCE_DIR="$PWD/deps/Irrlicht" \
	-DRUN_IN_PLACE=TRUE -DENABLE_GETTEXT=TRUE \
	-DBUILD_UNITTESTS=TRUE \
	-DBUILD_SERVER=TRUE ${CMAKE_FLAGS}
cmake --build build --parallel $(($(nproc) + 1))
