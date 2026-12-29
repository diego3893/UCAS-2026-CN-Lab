#!/bin/bash
# 在客户端当前目录生成指定字节数的随机文件，默认4MiB。
set -eu
head -c "${1:-4194304}" /dev/urandom > client-input.dat
