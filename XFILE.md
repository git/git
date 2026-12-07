1.4-dev.4 的双机邀请、主机和目录选择、Docker 与 Mac 直连步骤见[配对与点对点传输](contrib/xfile/配对与点对点传输.md)。以下为源码编译及基础测试命令。

## 单线程编译

make -j1 \
  DEVELOPER=1 \
  NO_RUST=YesPlease \
  NO_GETTEXT=YesPlease \
  all

编译完测试：

./git --version
./git xfile --version

## Git 原生集成测试

(cd t && sh t7529-xfile.sh -i -v)

## XFile 扩展综合测试

sh contrib/xfile/check.sh "$PWD/git"

保存日志：

set -o pipefail

sh contrib/xfile/check.sh "$PWD/git" \
  2>&1 | tee /tmp/xfile-check.log

echo $?
