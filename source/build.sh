set -e
cd "$(dirname "$0")/src"
x86_64-w64-mingw32-windres pet.rc -O coff -o /tmp/pet.res
x86_64-w64-mingw32-g++ -O2 -s -Wall -municode -mwindows -static pet.cpp /tmp/pet.res -o ../../ChibiPet.exe -lgdi32 -luser32 -lshell32 -ladvapi32 -ldwmapi
