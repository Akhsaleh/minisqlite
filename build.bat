@echo off
setlocal
if not exist build mkdir build

set CFLAGS=-std=c11 -Wall -Wextra -Werror -O2 -Iinclude
set CORE=src\pager.c src\catalog.c src\btree.c src\table.c src\sql.c src\executor.c src\db.c

echo Building MiniSQLite CLI...
gcc %CFLAGS% %CORE% src\main.c -o build\minisqlite.exe
if errorlevel 1 exit /b 1

echo Building embedding demo...
gcc %CFLAGS% %CORE% examples\embed_demo.c -o build\embed_demo.exe
if errorlevel 1 exit /b 1

echo Building automated test suite...
gcc %CFLAGS% %CORE% tests\test_db.c -o build\test_db.exe
if errorlevel 1 exit /b 1

echo Build succeeded. Outputs in build\
endlocal
