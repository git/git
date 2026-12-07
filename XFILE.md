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
