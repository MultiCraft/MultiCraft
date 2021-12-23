#! /bin/bash -e

mkdir build
cd build
cmake -DCMAKE_BUILD_TYPE=Debug \
	-DUSE_SDL=ON \
	-DIRRLICHT_SOURCE_DIR="../deps/Irrlicht" \
	-DRUN_IN_PLACE=TRUE -DENABLE_GETTEXT=TRUE \
	-DBUILD_UNITTESTS=TRUE \
	-DBUILD_SERVER=TRUE ${CMAKE_FLAGS} ..
make -j$(($(nproc) + 1))
