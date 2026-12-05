# Git XFile 开发交付

本分支为 Git 增加 C 内建命令 `git xfile` 和 `git xfile--service`。普通代码继续通过 Git 远端提交、克隆和拉取。协作文件使用独立的加密保险库，授权绑定到设备公钥、项目和条目。一个含五个子命令的开发版 Git 可以完成现场联调，正式放行状态见随包验收报告。

## 从源码安装

在解开的 Git 源码根目录执行以下命令。安装到用户自己选择的前缀，首次安装与已有 Git 并行安装采用同一流程。使用 Git 上游 INSTALL 中的系统构建工具。上游开发分支默认也编译 Rust 模块，XFile 自身只增加 C 代码。

```sh
prefix="$HOME/.local/opt/git-xfile-dev"
make -j4 prefix="$prefix" RUNTIME_PREFIX=YesPlease all
make prefix="$prefix" RUNTIME_PREFIX=YesPlease install
"$prefix/bin/git" version --build-options
"$prefix/bin/git" --list-cmds=builtins
"$prefix/bin/git" xfile --version
```

只具备 C 工具链时，可在两条 make 命令上同时加 NO_RUST=YesPlease，缺少 msgfmt 时可同时加 NO_GETTEXT=YesPlease。两项属于此版上游 Git 的构建选择。在 macOS 上使用 Apple Command Line Tools、Git INSTALL 所列系统依赖及独立前缀。终端和 IDE 分别选择安装前缀内的 Git。恢复原版本时切回原 Git 的绝对路径，保留钥匙、工作文件及 XFile 保险库。

## 配对和使用

在两台设备上分别初始化身份，交换和核对公钥，然后导入本机私有配置。下列命令假设 A 已配对 B，B 信任 A。配对文件、32 字节解锁文件、逐条授权和各网络模式的完整示例见[配对与点对点传输](配对与点对点传输.md)。

```sh
# A 的工作树。先从 Git 的跟踪状态和历史确认资料的原有可见范围。
git ls-files -- design/md/EVT/CAD/InkMind_Assy_EVT_A01.step
git xfile add --dry-run -- design/md/EVT/CAD/InkMind_Assy_EVT_A01.step
git xfile add --to=B -- design/md/EVT/CAD/InkMind_Assy_EVT_A01.step
git xfile add --to=B --ttl=24h -- private/calibration.json
git xfile--service run --role=peer

# B 的工作树。正常克隆先取代码，下面按已核准的设备和文件取资料。
git xfile list --available --json
git xfile clone --host=A --file=design/md/EVT/CAD/InkMind_Assy_EVT_A01.step
git xfile clone --host=A --sealed-only --file=private/calibration.json
git xfile list --json
```

owner 撤销后阻止后续授权。已经解封的明文由接收者掌握。del、clean 和 gc 的权限不同，前两者解除登记并保留工作文件，gc 回收无引用和过期数据。已登记路径和普通源码的暂存、清理及检出保护见测试脚本。先前提交过的 212 MiB STEP 仍位于原有 Git 历史中，忽略只能保护后续使用。

首次原子恢复需要保险库和目标目录位于同一个文件系统。对于外置项目盘，可在项目树外创建权限 0700 的私有目录并导出 XFILE_VAULT_DIR 指向它。XFILE_HOME 仍指向本机身份目录，XFILE_UNLOCK_FILE 放在工作树和保险库之外。发布端和接收端分别保管自己的解锁文件。

## 中继与显式自动领取

在独立可信渠道向中继与两个端点预置同一条中继线路的随机准入材料，文件恰好 32 字节、权限 0600，以 XFILE_RELAY_KEY_FILE 指向该文件。每个发布端可使用单独中继监听端口及准入密钥。中继运行如下命令。发布端设置 listen 为 relay:RELAY:7362，接收端将 A 的端点设为相同的 relay 地址。双方均向中继建立出站连接。中继处理连接与流量，两端仍独立认证并检查逐条授权。

```sh
git xfile--service run --role=relay --listen=tcp:0.0.0.0:7362
```

普通 clone 默认只取源码。首次需要自动领取时，在本机受保护 Git 配置显式指定 xfile.autoClone=approved、xfile.autoOrigin（原始远端 URL 完全匹配）、xfile.autoHost 和可重复的 xfile.autoPick（file=相对路径或 dir=目录条目）。先把目标工作树绝对路径写入已验证的本机配对 profile。允许在已有的空目录内执行 git clone。profile 定位本地项目；新工作树另有独立随机实例，同路径重建不会继承旧保险库。已授权实例的 workspaceID 或 origin 发生变化时，重新使用独立工作树和明确的授权。未成功的自动领取会保留正常克隆结果。

## 验证

从 Git 源树根目录，运行内建工作树回归和联调。Python 3.11 以上用于生成合成测试夹具和检查输出。日常 XFile 操作不调用 Python。crypto_oracle.py、noise_interop.py 和 vault_manifest.py 的独立对照测试另需 Python cryptography，仅属于测试环境。

```sh
(cd t && sh t7529-xfile.sh -i -v)
sh contrib/xfile/check.sh "$PWD/git"
python3 contrib/xfile/tests/e2e.py "$PWD/git" --large
python3 contrib/xfile/tests/delegate.py "$PWD/git" --wait-ttl
python3 contrib/xfile/tests/bench212.py "$PWD/git" --samples 30
```

开发调试可用 make DEVELOPER=1 构建，断点设置为 cmd_xfile、xp_fetch、xv_receive 和 xfile_install_rule。Git 通用 Trace2 可能记录调用参数，对真实私密路径应使用私有日志目录。完整 Git 回归可运行 make test，Meson 可运行 meson setup、meson compile 和 meson test。使用离线生成的测试夹具复查密文、拒绝、撤销、续传、并发及工作树原子应用。正式包的上游评审、正式签名与实机结果见发布验收报告。
