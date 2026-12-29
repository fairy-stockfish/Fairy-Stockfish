#!/bin/bash
# build and run the tests of the C++ API, requires "make lib" in src first

error()
{
  echo "API testing failed on line $1"
  exit 1
}
trap 'error ${LINENO}' ERR

echo "API testing started"

${CXX:-g++} -std=c++17 -Wall -Wextra -O2 $EXTRACXXFLAGS -I. ../tests/api.cpp libfairystockfish.a \
  -lpthread -o api_test.exe
./api_test.exe variants.ini
rm api_test.exe

echo "API testing OK"
