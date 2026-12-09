# Git XFile 1.4-dev.7 使用手册

用普通 Git 同步项目代码，用 XFile 在设备间领取大文件或私密文件。项目远端保存发现和授权信息，文件正文通过经身份认证的设备连接传输。

## 第一章　用一条命令安装或切换 Git

| 当前电脑 | 安装后的效果 |
|---|---|
| 已安装 Apple、Homebrew、apt 等来源的 Git | 新版优先接管当前账户 Bash / Zsh 终端里的 `git` 命令。原有仓库继续使用原路径，已有工作文件、提交、分支和用户 Git 配置继续使用。 |
| 尚未安装 Git | 同一个安装器通过 HTTPS 下载固定版本源码，自动编译并安装。下载和编译都无需先执行 `git clone`。 |
| Windows | 在 **WSL 2 的 Linux 发行版**中使用上述任一方式。PowerShell、Git Bash 或 IDE 单独指定的 Windows `git.exe` 仍是各自的程序。 |

### 1. 安装

**macOS、Linux 或 WSL 2**　使用平时工作的账户，在保存下载文件的目录打开终端。若已下载配套的 [git-xfile-install.sh](./git-xfile-install.sh)，复制以下**一行**。已有 Git 和首次安装使用完全相同的命令。

```sh
bash ./git-xfile-install.sh && export PATH="$HOME/.local/opt/git-xfile/current/bin:$PATH"
```

这一行立即切换当前终端。安装器同时为以后新开的 Bash / Zsh 终端设置优先路径。**若只下载了本手册**，可展开下面的安装器，复制整个代码块一次，效果相同。

<details>
<summary>只有 XFILE.md？展开后复制这一块即可安装</summary>

在当前用户的 Bash / Zsh 终端执行。脚本结束后会在同一终端切换到刚安装的 Git。

</details>

**Windows 上的下载文件也可以从 PowerShell 运行。** 若文件在 Windows 的“下载”文件夹，在该文件夹打开 PowerShell，执行下列命令。脚本在名为 `Ubuntu` 的 WSL 2 发行版中安装。之后打开 Ubuntu 终端使用 `git xfile`。发行版使用其他名称时可用 `wsl -l -v` 查看，并替换命令中的 `Ubuntu`。

```powershell
wsl -d Ubuntu -- bash ./git-xfile-install.sh
```

首次启用 WSL 的电脑，先在管理员 PowerShell 运行下列一次性系统安装命令。按 Windows 提示重启并创建 Ubuntu 用户后，再运行安装器。[Microsoft WSL 安装说明](https://learn.microsoft.com/windows/wsl/install)

```powershell
wsl --install -d Ubuntu
```

### 2. 安装结果与适用范围

- **版本来源**为 `jeq430/git` 的 `xfile-dev` 提交 `5927b4957536bd370783218682cae81934f5e258`。安装器校验源码归档，运行 `make install` 并检查 XFile 版本。[源码提交](https://github.com/jeq430/git/commit/5927b4957536bd370783218682cae81934f5e258)
- **切换范围**是运行安装命令的 OS 账户。原 Git 仍可通过其原有绝对路径调用。若 IDE 固定调用旧 Git，请把 IDE 的 Git 可执行文件改到下方 `command -v git` 输出的路径。安装器会沿用旧 Git 能报告的系统配置目录，并为旧 Git 私有目录中可执行的额外凭据助手建立兼容链接。通过绝对路径配置的外部工具仍需在原位置可用。Docker 内以 root 安装对容器的 root 账户生效。
- **首次准备**。macOS 若尚未安装 Command Line Tools，需完成 Apple 的安装提示后重跑同一条命令。Debian / Ubuntu 缺少构建依赖时可能需要 sudo 或容器 root 权限。其他 Linux 发行版需具备 C 编译器、GNU make 和 Git 构建依赖。

安装器会报告结果。若想核对当前终端实际用的是哪个 Git，可运行：

```sh
command -v git
git --version
git xfile --version
```

预期路径为 `$HOME/.local/opt/git-xfile/current/bin/git`（实际输出会展开家目录），最后一行应显示 `git xfile 1.4-dev.7`。源码归档构建的 `git --version` 在本次 Linux 验证中显示 `2.56.GIT`，核对 XFile 版本请看最后一行。若 shell 已将 `git` 定义为别名或函数，可用 `type -a git` 查看实际优先项。

全新账户首次使用 XFile 时会自动创建设备身份；已有设备继续使用本账户原有的状态与解锁材料。

<details>
<summary>开发者可选：从源码分支编译，运行原生测试和扩展测试</summary>

已经安装后的日常使用可直接进入第二章。需要在源码中调试时，复制下面的命令。

```sh
git clone --branch xfile-dev https://github.com/jeq430/git.git git-xfile-src &&
cd git-xfile-src &&
git switch --detach 5927b4957536bd370783218682cae81934f5e258 &&
make -j1 DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease all &&
./git xfile --version
```

```sh
(cd t && sh t7529-xfile.sh -i -v)
```

在 Bash / Zsh 中运行综合测试并保存日志。需要 Python 3。退出码 0 表示脚本成功，跳过项以日志为准。

```sh
set -o pipefail
sh contrib/xfile/check.sh "$PWD/git" </dev/null 2>&1 | tee /tmp/xfile-check.log
echo $?
```

</details>

## 第二章　八个真实使用场景

以下假设各机已安装 dev.7。**主机 A** 为 Docker Linux 工程机，**主机 B** 为 Mac M1，**主机 C** 为另一位同事的 Linux 工作站，**主机 D** 为 Windows 上的 WSL 2 验证机。每个代码块只在标明的主机上运行。

### 读懂示例里的名字和路径

| 示例里的值 | 谁来决定 | 实际操作怎么填 |
|---|---|---|
| 主机 A、B、C、D | 手册为四台设备起的代号 | 用来区分命令在哪台设备运行，无需在电脑上设置。 |
| `Host-A`、`Host-C` | 发布者用 `link --name` 自定义的**发布别名** | 可以照抄，也可以取 `CAD-Mac` 等名字。允许 1–63 个 ASCII 字母、数字、点、下划线或连字符，区分大小写。同一项目里的发布者请各用一个名字。 |
| `--host=Host-A` | 接收者从发布端输出或自己的选择菜单读取 | 填已经上线的发布别名。A 用 `--name=CAD-Mac` 发布，B 就用 `--host=CAD-Mac` 接收。若多机别名或 IP 相同，直接运行 `git xfile clone`，按菜单中的设备公钥区分。 |
| `--host=<IP>` | 接收者从已获授权的公告中选择数值地址 | 也可按公告中的局域网或公网候选 IP 筛选主机。此选项仅用于筛选已发现的来源。多人共用一个公网出口时优先选唯一别名。 |
| `$b_id`、`--to="$b_id"` | B 运行 `git xfile id` 取得的 **64 个十六进制字符** | B 把完整公钥发给 A。A 将它读入此终端的变量 `b_id`。`Host-A`、电脑名和 IP 均不能代替 B 的公钥。 |
| `xfdoc`、`lab-reports`、`private-calibration` | 发布机工作树中实际存在的目录 | 示例可换成自己的目录。接收者按发布的路径填写 `--dir`。路径相对于业务仓库根目录，文件名含空格时整体加引号。 |
| `$file`、`--file="$file"` | A 实际要发布的一个独立文件 | 示例把 STEP 的完整仓库相对路径放入变量 `file`。接收方指名领取时使用同一路径。单个文件须独立登记。 |
| `origin`、`$origin_url`、`$review_root` | `origin` 是这个业务项目的 Git 远端名 | A、B、C、D 使用相同的 origin URL 字符串。场景五自动读取 URL 并创建临时目录，这两个变量无需手填。 |

**怎样看真正的主机名？** 在发布用的 macOS、Linux、Docker 容器或 WSL 终端执行下面的命令。Docker 与 WSL 显示各自环境中的名称。自定义发布别名可以与此输出完全不同，无须改电脑名、DNS 或 hosts 文件。

```sh
hostname
```

首次无参数发布时，XFile 默认使用“整理后的系统主机名 + 连字符 + 设备公钥的前 12 个十六进制字符”。已有发布范围可能恢复之前保存的别名。**最终使用哪个名字，以 A 的 `Linked … via origin` 输出或 B 的菜单为准。** 场景一用默认名，场景三主动命名为 `Host-A` 和 `Host-C`。

**业务仓库准备。** 先进入本机的 InkMind 项目根目录。尚无工作树时，可在各机执行下例。若你使用其他项目，将下面的 URL 和 `cd` 目录一起换成自己的。项目需允许两端凭现有 Git 凭据在后台读写相应 XFile 引用。各场景可以分别演练，准备好场景中要共享的未跟踪路径即可。

```sh
git clone git@gitlab.com:xdevice1/inkmind.git && cd inkmind
```

### 场景一　主机 A 共享工程资料，主机 B 选择并领取

**主机 A** 把资料放在项目根目录的 `xfdoc/`（或把示例名称改成自己的目录），登记后上线。首次无参数 `link` 自动发布本工作树已登记的可共享目录，默认受众为能写本项目 XFile 请求引用且通过设备密钥验证的设备。

```sh
git xfile add xfdoc &&
git xfile link
```

**主机 B** 在终端选择与主机 A 发布输出一致的名称，再选择 `xfdoc`。传输结束后再复制第二个命令块。`list` 应显示 `ready`，`ls-files` 输出应为空。

```sh
git xfile clone
```

```sh
git xfile list --json
git check-ignore -v xfdoc/
git ls-files -- xfdoc
```

从 dev.6 升级时，裸 `link` 保留上一次已确认的目录范围。历史 `xfdoc` 若仅登记过，主机 A 首次可用 `git xfile link --dir=xfdoc` 明确发布。

### 场景二　主机 A 只把一份装配 STEP 发给主机 B

**主机 B** 打印设备公钥，通过可信渠道发给主机 A。

```sh
git xfile id
```

**主机 A** 确保这份 STEP 是独立登记的文件，且未放进已公开的父目录。复制下面两行，再粘贴 B 的完整公钥并回车。

```sh
printf '请粘贴主机 B 的 64 位十六进制公钥，然后回车：'
IFS= read -r b_id
```

**主机 A** 在同一终端登记文件，停止当前发布，定向上线。

```sh
file='design/md/EVT/CAD/InkMind_Assy_EVT_A01.step'
git xfile add --local-only -- "$file" &&
git xfile link --stop &&
git xfile link --name=Host-A --file="$file" --to="$b_id" &&
sha256sum "$file"
```

**主机 B** 在菜单选择 A 刚刚设定的发布别名 `Host-A`，再选择这份 STEP。随后检查文件 SHA-256 摘要，应与主机 A 相同。摘要用于核对文件内容。前面 `git xfile id` 打印的设备公钥用于授权。未获该定向授权的主机 C 看不到该文件名。

```sh
git xfile clone
```

```sh
shasum -a 256 design/md/EVT/CAD/InkMind_Assy_EVT_A01.step
```

### 场景三　主机 A、C 同时发布，主机 D 按主机或目录选取

**主机 A** 提供已有的 `xfdoc/`。用固定别名方便主机 D 选择。

```sh
git xfile add xfdoc &&
git xfile link --stop &&
git xfile link --name=Host-A --dir=xfdoc
```

**主机 C** 将测试报告放入独立的 `lab-reports/`，发布到同一项目。

```sh
git xfile add lab-reports &&
git xfile link --stop &&
git xfile link --name=Host-C --dir=lab-reports
```

**主机 D** 根据需要复制以下三种方式之一。这里能直接写 `Host-A` 和 `Host-C`，因为上面两台发布机已显式设置这两个名字。多来源一起领取时，应使用互不重叠的目标路径。

只取主机 A 的 `xfdoc`：

```sh
git xfile clone --host=Host-A --dir=xfdoc
```

领取主机 C 提供给 D 的全部条目：

```sh
git xfile clone --host=Host-C --all
```

领取所有在线来源提供给 D 的全部授权条目：

```sh
git xfile clone --all
```

### 场景四　主机 A 更新已发布目录，主机 B 获取新版

**主机 A** 修改完 `xfdoc/` 中的文件后，重新登记并发布当前快照。XFile 按快照同步，每次修改内容后需重新登记。

```sh
git xfile link --stop &&
git xfile add xfdoc &&
git xfile link --name=Host-A --dir=xfdoc
```

**主机 B** 在原工作树重新领取。若 B 自己改过同名文件，先保存这份改动并处理冲突，再重试。

```sh
git xfile clone --host=Host-A --dir=xfdoc &&
git xfile list --json
```

### 场景五　主机 D 先收密文，验收时再展开文件

**主机 A** 保持场景三或四中的 `Host-A` 在线。**主机 D** 从当前业务仓库新建一个干净的验收工作树。这样可观察到从密文到明文的变化。

```sh
origin_url=$(git config --get remote.origin.url) &&
review_root=$(mktemp -d) &&
git clone --quiet "$origin_url" "$review_root/inkmind" &&
cd "$review_root/inkmind" &&
git xfile clone --host=Host-A --dir=xfdoc --sealed-only &&
git xfile list --json
```

预期状态为 `sealed`，新工作树内尚无明文 `xfdoc/`。要查看文件时，保持 A 在线，在**主机 D 的同一终端**执行：

```sh
git xfile clone --host=Host-A --dir=xfdoc &&
git xfile list --json &&
ls xfdoc
```

预期状态变为 `ready`。已在其他工作树落盘的明文会保留。

### 场景六　主机 A 同时保存公共资料和本机私密资料

**主机 A** 准备两个不重叠的目录。`xfdoc/` 用于项目共享，`private-calibration/` 存放本机标定资料。本例假设 `xfdoc` 在 dev.7 中以普通 `add` 首次登记。

```sh
git xfile add xfdoc &&
git xfile add --local-only -- private-calibration &&
git xfile link --stop &&
git xfile link --name=Host-A --auto
```

**主机 C** 领取当前范围。`xfdoc` 可见，`private-calibration` 不在本次授权清单。主机 A 此处使用 `--auto`。发布端显式 `link --all` 会把本地专用目录也纳入公开范围。

```sh
git xfile clone --host=Host-A --all &&
git xfile list --json
```

### 场景七　主机 A 结束共享，保留双方已有工作文件

**主机 A** 停止服务并仅撤销 `xfdoc` 的登记。结束后，本机 `xfdoc/` 和其忽略规则仍在，新接收者无法再向 A 领取这份发布。

```sh
git xfile link --stop &&
git xfile del -- xfdoc &&
git xfile list
git check-ignore -v xfdoc/
```

**主机 B** 若已完成接收，仍可使用已有文件。

```sh
ls xfdoc
```

### 场景八　主机 B 看不到已经登记的资料，或提示 exit 5

**主机 A** 若打算继续共享原来的范围，先查看登记，再以前台模式重开发布。终端显示上线信息后保持打开。`published` 只说明本机已有快照。

```sh
git xfile list
git xfile link --stop && git xfile link --foreground
```

**主机 B** 检查是否能读取远端公告，再申请授权。此时 A 已上线，第一条命令应列出公告引用。

```sh
git ls-remote origin 'refs/xfile/v6/offers/*'
git xfile clone
```

读取失败先排查 B 的 DNS 和 Git 凭据。能读到公告却拿不到授权时，核对双方 origin URL、B 的请求引用写权限及 A 的设备授权范围。已能选目录但传输失败，再检查两端 TCP 可达性。默认支持正向或反向直连，双方均阻止入站时需要另有可达中继。

## 第三章　git xfile 命令与参数

下表均在实际项目的工作树中使用。命令里的 `<…>` 替换为实际值，`--` 表示其后是路径。文件名有空格时加引号。

| 命令 | 功能与参数 |
|---|---|
| `git xfile add [选项] -- <路径>` | 将一个未被 Git 跟踪的文件或目录登记为本地快照。再次执行会刷新内容并保留既有共享范围。`--dry-run` 预览条目数和字节数。`--local-only` 设为本机专用，清除逐设备授权和代理。`--ttl=24h` 或 `--ttl=7d` 设置有效期，接受正整数小时或天。 |
| `git xfile add --to=<别名> [--serve-via=<别名>] -- <路径>` | 用于已配对设备。`--to` 可重复，本次列出的设备替换原接收名单。`--serve-via` 可重复，允许指定设备代为提供密文，代理须在有效接收名单内。`--local-only` 与 `--to` 互斥。给新设备定向发一个文件见场景二。此处 `add --to` 使用已配对别名，单文件 `link --to` 可直接用接收方完整公钥。 |
| `git xfile link [选项]` | 在 Git 远端发布公告，默认在后台运行。首次裸 `link` 发布新登记的可共享目录，以后沿用已成功保存的模式或明确选定的范围。`--auto` 切回自动范围，`--dir=<路径>` 只发布一个已登记目录，`--all` 显式发布所有有效的本机目录快照。三者择一。`--name=<别名>` 自定义接收菜单中的发布名称，`--foreground` 在前台运行并显示诊断。 |
| `git xfile link --file=<路径> --to=<设备>` | 本次仅向一个设备发布一个独立登记的文件。两个参数必须成对使用。设备填接收方的完整公钥或当前工作树已配对的可信别名。仅在发布菜单中见过一个名字，并不会自动建立可信配对。可加 `--name`、`--foreground`。收发两端均需 dev.7。 |
| `git xfile link --stop` | 停止当前工作树的发布服务，保留登记。此参数单独使用。一个设备在同一项目同时运行一份发布，切换范围前先停止当前服务。 |
| `git xfile clone [选项]` | 在当前工作树接收。无参数时选择发布主机及条目。`--host=<别名或IP>` 限定来源，可填公告中的数值 IP。`--dir=<路径>` 取一个目录，同名时用完整路径。`--file=<路径>` 精确匹配独立登记文件的仓库相对路径。`--all` 取所有已获授权的条目，可与 `--host` 组合。目录、文件、全部三种选择互斥。`--sealed-only` 仅保存已验证的密文，工作树暂不生成明文。 |
| `git xfile list [--available] [--json]` | 默认列出本工作树的条目。`published` 表示本机已登记，`ready` 表示已接收并落盘，`sealed` 表示仅有密文，`expired` 表示已到期。`--json` 输出结构化结果。`--available` 查询传统配对节点的可用条目。查看 Git-origin 上线的来源请用 `git xfile clone`。 |
| `git xfile id` | 输出当前账户的完整设备公钥，供对方定向授权。首次使用可自动建立身份。 |
| `git xfile del -- <路径>` / `git xfile clean` | `del` 撤销一个本地发布或移除一条接收登记。`clean` 清除当前工作树的全部发布和接收登记。两者均保留工作文件和本地忽略保护。 |
| `git xfile invite --dir=<路径>` / `git xfile invite --all` | 通过一次性邀请配对一台设备，有效期 5 分钟。`--dir` 指定一个已登记目录，`--all` 选择全部有效本机目录。`--name=<别名>` 设置邀请方名称。`--interface=<本机IPv4或none>` 选择或关闭组播。`--port=<端口>`、`--data-port=<端口>` 分别设置邀请和数据 TCP 端口，默认 47361、47362，两者须不同。`--code` 启用一次性邀请码。 |
| `git xfile clone --interactive` 及邀请参数 | 在终端进行交互选择或配对。`--connect=tcp:<IPv4>:<端口>` 直接连接可达的邀请端口，`--name=<别名>` 设置接收设备别名，`--interface=<本机IPv4或none>` 选择发现接口，`--code` 使用发布方通过独立渠道交付的邀请码。指纹模式需双方核对并确认。邀请参数不与 `--dir`、`--file` 同用，`--connect` 不与 `--host` 同用。 |
| `git xfile -h` / `--help-all` / `--version` | 分别查看常用示例、完整语法和 XFile 版本。`git --version` 显示 Git 自身版本。 |

**默认谁能收？** 能向同一远端项目的 XFile 请求引用写入、并能证明持有设备私钥的设备。管理员可以用受保护的 `xfile.allowedDevice` 公钥名单进一步限制接收方。只读凭据可以克隆代码，申请 XFile 授权还需写入请求引用。

**两端的 `--all`。** 在自动发布模式下，主机 A 会排除本机专用、逐设备授权、代理、接收、过期和独立文件条目。主机 A 显式执行 `link --all` 会把本机专用或原先仅向个别设备授权的有效目录也公开给当前受众。主机 B 的 `clone --all` 只能领取 B 已获授权的条目。

<details>
<summary>维护命令完整列表（日常使用可跳过）</summary>

下表省略共同前缀 `git xfile--service`。日常登记、发布、接收用上表即可。

| 子命令 | 用途 |
|---|---|
| `identity init`、`identity show` | 显式建立或复用本机身份、显示公钥。重复初始化保留原身份。 |
| `keychain import` | macOS 将已有文件解锁身份迁移到钥匙串。迁移时指定原 `XFILE_UNLOCK_FILE` 和 `XFILE_UNLOCK_BACKEND=keychain`。 |
| `config check --file <配置文件>`、`config import --file <配置文件>` | 检查、导入传统配对配置。`--file` 和路径是两个参数。 |
| `audit [--json]`、`gc` | 查看当前工作树最近的生命周期记录，或恢复未完成的本机事务并回收过期、无引用的保险库数据。 |
| `protect release -- <路径>` | 在 `del` 或 `clean` 后，明确解除该路径的 XFile 保护，供普通 Git 重新管理。 |
| `run --role=peer`、`run --role=relay --listen=tcp:<地址>:<端口>` | 前台运行已配对的数据节点，或运行已部署的 TCP 中继。中继参与方须预置 32 字节的私有准入文件，由 `XFILE_RELAY_KEY_FILE` 指定。 |
| `hub init --origin=<URL> --endpoint=tcp:<主机>:<端口> --bundle=<绝对路径>` | 管理员初始化独立协调器，导出含准入秘密的配置包。 |
| `hub enroll --bundle=<绝对路径>`、`hub run --listen=tcp:<地址>:<端口>` | 为设备导入准入包，或启动协调器监听。已部署的两端通过受保护的 `xfile.linkBackend=coordinator` 选择该模式。 |

</details>
