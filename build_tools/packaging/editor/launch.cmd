@echo off
rem 从任意工作目录启动引擎：把工作目录固定到脚本所在目录。
cd /d "%~dp0"
start "" "corona_engine.exe" %*
