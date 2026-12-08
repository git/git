# Git XFile 开发交付

dev.7 的日常用法只需三条命令。在发布端执行 `git xfile add xfdoc` 登记目录，再执行 `git xfile link`，接收端在同一项目执行 `git xfile clone`。首次裸 link 自动发布可共享目录，默认接收者是有权写入本项目 XFile 请求引用的设备。接收文件后 `git xfile list --json` 显示 `ready`。查看速查帮助可运行 `git xfile -h`，完整参数见 `git xfile --help-all`。

发布端需要限定到一台设备时，先让接收者执行 `git xfile id`，通过双方信任的渠道核对完整公钥。在发布端登记 `git xfile add --local-only -- model.step`，停止当前发布后运行 `git xfile link --file=model.step --to=<接收设备公钥>`。接收端执行 `git xfile clone` 即可选择文件。从 dev.6 升级时保留已保存的发布范围；仅本地登记过的旧目录可以用 `git xfile link --dir=xfdoc` 指定上线。

[dev.7 开发设计](dev7-design.md) · [迭代清单与验收门槛](dev7-validation.md) · [dev.6 网络与诊断](link-dev6.md) · [托管协调器](link-dev5.md)

本分支为 Git 增加 C 内建命令 `git xfile` 和 `git xfile--service`。普通代码继续通过 Git 远端提交、克隆和拉取。协作文件使用独立的加密保险库，授权绑定到设备公钥、项目和条目。1.4-dev.4 增加一次性邀请。发布者指定授权目录，接收者从新克隆或已有的工作树选择主机和目录。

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

## 安装后首次使用

安装支持 XFile 的 Git 后，在现有项目的工作树中直接执行下面的命令。将 `xfdoc` 替换为实际存在、尚未被 Git 跟踪的文件或目录。

```sh
git xfile list --json
git xfile add --local-only -- xfdoc
git xfile list --json
git check-ignore -v -- xfdoc/
```

在全新工作树中，第一次列举输出 `[]`。首个 XFile 操作（也可以直接执行 `git xfile clone`）会按当前操作系统账号准备身份。Linux 和 macOS 通常使用 `~/.local/state/git-xfile`。若 `~/.local/state` 属于 root、权限为 0755，且确认该处尚无 XFile 状态，新设备会在 `~/.git-xfile-state` 初始化，以后继续使用该目录。两种状态目录均为 0700。

Linux 自动生成 32 字节随机解锁材料，保存在 `~/.xfile-device-unlock`（0600）。全新 macOS 设备使用登录用户的钥匙串。每个账号首次使用时会获得自己的身份，制作 Docker 镜像时仅需安装程序。需要核对完整公钥时运行 `git xfile--service identity show`。

从 dev.2 升级时保留原状态目录、解锁材料和保险库。使用上述标准路径时可以直接使用新版；自定义过路径的设备继续提供原有覆盖设置。用 `identity show` 核对升级前后的公钥，再用 `git xfile list --json` 核对既有登记。旧身份的解锁材料缺失或钥匙串拒绝访问时，恢复原文件或解锁原钥匙串再重试。

## 配对和使用

在同一局域网的两台设备安装 dev.4。发布端在项目里执行 `git xfile add -- xfdoc`，然后运行 `git xfile invite --dir=xfdoc` 并保持终端打开。接收端使用相同的 origin URL 运行交互式 `git clone`，或在已有克隆中运行 `git xfile clone`。选择发出邀请的主机，对照两台设备显示的整串指纹，相同时在双方终端各输入 `yes`。接收端选择目录编号或 `all`，再确认接收。两端自动保存配对，已有设备的授权继续有效。Docker Desktop 与 macOS 宿主间的直连命令、端口和测试见[配对与点对点传输](配对与点对点传输.md)。

下面的单文件示例假设 A 和 B 已相互配对。预先交换完整公钥、导入本机私有配对文件的流程仍适用于已有部署和中继环境。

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

首次原子恢复需要保险库和目标目录位于同一个文件系统。对于外置项目盘，可在项目树外创建权限 0700 的私有目录并导出 XFILE_VAULT_DIR 指向它。本机身份目录仍使用原路径。采用文件后端时，将解锁文件放在工作树和保险库之外。发布端和接收端分别保管自己的解锁材料。

## 中继与显式自动领取

在独立可信渠道向中继与两个端点预置同一条中继线路的随机准入材料，文件恰好 32 字节、权限 0600，以 XFILE_RELAY_KEY_FILE 指向该文件。每个发布端可使用单独中继监听端口及准入密钥。中继运行如下命令。发布端设置 listen 为 relay:RELAY:7362，接收端将 A 的端点设为相同的 relay 地址。双方均向中继建立出站连接。中继处理连接与流量，两端仍独立认证并检查逐条授权。

```sh
git xfile--service run --role=relay --listen=tcp:0.0.0.0:7362
```

交互式 clone 在代码检出后短暂查找相同 origin 的邀请。没有匹配邀请和既有配对时直接结束。可用 `git config --global xfile.autoClone off` 关闭 clone 后的询问，使用 `ask` 恢复默认交互。脚本需要预先批准的自动领取时，在本机受保护 Git 配置显式指定 xfile.autoClone=approved、xfile.autoOrigin（原始远端 URL 完全匹配）、可选的 xfile.autoHost 和可重复的 xfile.autoPick（file=相对路径或 dir=目录条目）。先把目标工作树绝对路径写入已验证的本机配对 profile。允许在已有的空目录内执行 git clone。profile 定位本地项目；新工作树另有独立随机实例，同路径重建不会继承旧保险库。已授权实例的 workspaceID 或 origin 发生变化时，重新使用独立工作树和明确的授权。未成功的自动领取会保留正常克隆结果。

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

## 1.4-dev.2 的迁移与验收

从 dev.1 升级时保留原身份目录、保险库、解锁文件和本机排除规则。新版直接读取既有登记和密文。已有版本继续使用各自原来的读权限。新协商使用至多四条加密数据流，发送和接收按同一设备状态目录共用八个数据槽。新对旧、旧对新都保留顺序取数；新对新支持经过认证的不连续密文范围恢复。协议和中继兼容说明见 [range-protocol.md](range-protocol.md)。

普通工作树里的发布捕获会先安装路径保护，再释放 Git 的通用索引锁。用 `git xfile--service audit --json` 检查本机最近 256 条登记、授权和恢复变更。结果包含私密路径和设备公钥，请保存在受控本机。Unicode 15.1 名称验证考虑规范等价、大小写折叠与平台保留名。macOS 钥匙串与文件解锁材料的迁移见[钥匙串与恢复](钥匙串与恢复.md)。

InkMind 实物样本可在持有该文件的 Mac 上做只读验收。脚本从原文件读取字节，把 Git blob ID 与此前 GitLab 指出的 ID 进行对照，在新建的私有临时仓库运行 A、B、C 三个身份的检查。它会报告恢复前后 SHA-256、同仓无权设备的拒绝及 Git 远端对象对照。该操作同时需要原文件之外的临时空间。同一台 Mac 的结果只能计入本机验收。

```sh
python3 contrib/xfile/tests/real_asset.py "$XFILE_GIT" \
  "/Users/btq/ws/feyn/inkmind/design/md/EVT/CAD/InkMind_Assy_EVT_A01.step" \
  --expected-blob 076211b9e0ebcbcb5dabd339f260213506fee29d --unix
```

## Windows 主机上的 WSL 2 验收

dev.6 的数据服务运行在 Linux 和 macOS。Windows 原生构建的 `git.exe` 能显示 XFile 版本和帮助，尚未实现本机设备密钥、连接和文件同步。已有 WSL 2 的 Windows 主机可以在发行版内编译并运行本项目的 Linux Git。把工作树和设备状态放在发行版的 Linux 文件系统中，例如 `/home/jeq430/ws/git`。工作树、Git 凭据和生成的设备身份均归这个 Linux 账户使用。

在 PowerShell 运行 `wsl.exe --list --verbose` 确认发行版的 VERSION 为 2。以下示例假设发行版名为 Ubuntu，已安装 Git 构建工具和 Python 3，源码及补丁位于上述路径。

```powershell
wsl.exe -d Ubuntu --cd /home/jeq430/ws/git --exec make -j1 DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease all
wsl.exe -d Ubuntu --cd /home/jeq430/ws/git --exec python3 contrib/xfile/tests/wsl_zero_config.py ./git
```

测试在 Linux 用户主目录下建立临时裸仓库、两个工作树和两个独立的设备状态目录。A 执行 `xfile add`、`xfile link` 自动发布，B 直接执行 `xfile clone` 并选择 `all`。测试核对目录状态、逐文件 SHA-256 和 Git 忽略规则，退出后清理临时工作区。输出的 `kernel`、`bytes`、`sha256` 和 `ready` 可用于记录这次发行版内的双设备验收。不同物理主机与公网链路需要分别验收。
