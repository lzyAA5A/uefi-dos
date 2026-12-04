ECHO ==========================================
ECHO   UEFI-DOS benchmark -- stage 1 of 3
ECHO   16-bit real mode (the Windows 1.x path)
ECHO ==========================================
TOOLS\AUTOBANC
ECHO
ECHO ==========================================
ECHO   stage 2 of 3 -- native 64-bit
ECHO ==========================================
RUN64 TOOLS\BENCH64.EXE
ECHO
ECHO ==========================================
ECHO   stage 3 of 3 -- the report
ECHO ==========================================
TYPE B*.TXT
ECHO
ECHO BENCH32.EXE is the 32-bit twin; a 64-bit kernel runs only
ECHO 64-bit images, so boot BOOTIA32.EFI to use it.
