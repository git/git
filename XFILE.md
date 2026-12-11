# Git XFile 1.4-dev.7 使用手册

用普通 Git 同步项目代码，用 XFile 在设备间领取大文件或私密文件。项目远端保存发现和授权信息，文件正文通过经身份认证的设备连接传输。正文独立于 Git 对象库，远端会产生少量发现、授权和续约元数据。

## 第一章　下载、编译与安装

本手册对应 `xfile-dev` 提交 `28e278bd324e3d0464716d3a4cc81eaade53bc00`，XFile 版本为 `1.4-dev.7`，更新于 2026-12-09。下文的源码地址用于获取 XFile 开发版，业务演练使用第二章的公开参考项目。[源码基线](https://github.com/jeq430/git/commit/28e278bd324e3d0464716d3a4cc81eaade53bc00)

### 1. 已有 Git，下载后直接安装

在 macOS、Linux 或 WSL 2 终端执行。安装器默认单线程编译，自动校验源码、执行 `make install`，并设置当前账户的新终端路径。

```sh
git clone --depth=1 --branch xfile-dev https://github.com/jeq430/git.git git-xfile-src &&
cd git-xfile-src &&
/bin/sh ./contrib/xfile/git-xfile-install.sh &&
export PATH="$HOME/.local/opt/git-xfile/current/bin:$PATH" &&
git xfile --version
```

已经下载源码的电脑，进入源码根目录后只需执行下面一行。首次安装与切换已有 Git 使用同一安装器。

```sh
/bin/sh ./contrib/xfile/git-xfile-install.sh && export PATH="$HOME/.local/opt/git-xfile/current/bin:$PATH" && git xfile --version
```

### 2. 尚未安装 Git

下载并保存同名的 `git-xfile-install.sh`，在该文件所在目录执行上面的一行即可。下载源码由安装器经 HTTPS 完成。[下载安装器](https://raw.githubusercontent.com/jeq430/git/28e278bd324e3d0464716d3a4cc81eaade53bc00/git-xfile-install.sh)

已经有 `curl` 的电脑，也可直接复制以下命令。

```sh
curl -fL --retry 2 \
  https://raw.githubusercontent.com/jeq430/git/28e278bd324e3d0464716d3a4cc81eaade53bc00/git-xfile-install.sh \
  -o git-xfile-install.sh &&
/bin/sh ./git-xfile-install.sh &&
export PATH="$HOME/.local/opt/git-xfile/current/bin:$PATH" &&
git xfile --version
```

### 3. Windows

将 `git-xfile-install.cmd` 与 `git-xfile-install.sh` 放在同一个目录。双击 `.cmd`，或者在 PowerShell 中执行下面一行。启动器会显示选择的 WSL 2 用户发行版，完成后进入该发行版的 Linux 终端使用 Git。[Windows 启动器](https://raw.githubusercontent.com/jeq430/git/28e278bd324e3d0464716d3a4cc81eaade53bc00/git-xfile-install.cmd)

```powershell
.\git-xfile-install.cmd
```

首次启用 WSL 2 时，按启动器和 Windows 提示确认系统安装，完成必要的重启及 Linux 账户创建后再运行同一入口。已有 WSL 2 且缺少 Git 时，安装器可直接完成 Git 首装。dev.7 的 Windows 使用环境为 **WSL 2 中的 Linux Git 与 Linux 工作树**，原生 Windows `git.exe` 的 XFile 数据服务仍待实现。[Microsoft WSL 安装说明](https://learn.microsoft.com/windows/wsl/install)

### 4. 安装结果与版本检查

| 当前环境 | 安装行为 |
|---|---|
| 已有 Apple、Homebrew、apt 等来源的 Git | 当前账户新开的 Bash / Zsh 终端优先使用安装版。IDE 若固定指定了 Git 路径，可改为下方命令打印的路径。Docker 中以 root 安装，对容器的 root 账户生效。 |
| 尚无 Git | 自动下载固定版本源码并验证 SHA-256，编译安装到当前账户。 |
| macOS 缺少编译工具 | 安装器发起 Command Line Tools 安装。完成 Apple 提示后在终端回车继续。 |
| Debian / Ubuntu、采用 dnf 的发行版、Alpine 缺少构建依赖 | 安装器尝试通过 apt、dnf 或 apk 补齐依赖，按需要请求 sudo 授权。其他发行版需具有 C 编译器及脚本列出的构建依赖。 |
| 临时目录禁止执行程序 | 在账户安装位置建立私有构建目录，并先检查该位置的执行能力。 |

安装完运行下面的检查。首行应指向 `$HOME/.local/opt/git-xfile/current/bin/git`，末行应显示 `git xfile 1.4-dev.7`。Git 自身的版本字符串随源码获取方式而变化，以实际输出为准。

```sh
command -v git
git --version
git xfile --version
```

安装器只需运行一次，新终端会自动使用安装版。上面一行中的 `export PATH` 用于立即切换发起安装的当前终端。首次调用 XFile 自动选择状态目录和解锁方式、建立设备身份，跨设备共享按第二章显式发布。

安装器固定构建的产品源码为 `5927b4957536bd370783218682cae81934f5e258`。截至本手册基线，之后的提交只更新安装器、属性和手册，XFile 功能源码一致。[安装器实现](https://github.com/jeq430/git/blob/28e278bd324e3d0464716d3a4cc81eaade53bc00/git-xfile-install.sh)

### 5. 开发者手动编译与测试

需要从当前检出的源码构建时，先执行第 1 节的 clone 和 cd，再依次运行下列命令。默认使用单线程，便于资源较少的容器完成编译。

```sh
make -j1 DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease all
```

```sh
./git --version
./git xfile --version
```

```sh
(cd t && sh t7529-xfile.sh -i -v)
```

综合测试需要 Python 3，在 Bash / Zsh 中运行并保存真实退出码。详细测试结果和待验收项见 [XFILETEST.md](XFILETEST.md)。

```sh
export GIT_TEMPLATE_DIR="$PWD/templates"
set -o pipefail
sh contrib/xfile/check.sh "$PWD/git" </dev/null 2>&1 | tee /tmp/xfile-check.log
xfile_test_rc=$?
printf 'XFile test exit=%s\n' "$xfile_test_rc"
```

将自己编译的版本安装到当前用户时执行下面的命令，此处的安装前缀为 `$HOME/.local`。

```sh
make DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease prefix="$HOME/.local" install &&
export PATH="$HOME/.local/bin:$PATH" &&
git xfile --version
```

## 第二章　八个真实使用场景

以下假设各机已安装 dev.7。**主机 A** 为 Linux 或 Docker Linux 工程机，**主机 B** 为 macOS 工作站，**主机 C** 为同事的 Linux 工作站，**主机 D** 为 Windows 上的 WSL 2 验证机。每个代码块只在标明的主机上运行。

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

### 准备一个所有参与设备都能写入的演练仓库

公开参考项目采用 GitHub 的 `octocat/Hello-World`。先将它 fork 到自己的 GitHub 账户或团队，给参与者授予该 fork 的写权限。也可以直接选团队已有的可写仓库。[公开参考项目](https://github.com/octocat/Hello-World)

**主机 A、B、C、D** 分别运行下面的代码块，粘贴自己可写的 fork URL，然后回车。所有设备填写完全相同的 URL，保留相同的协议和 `.git` 后缀。`demo_origin` 是本终端临时变量，`xfile-demo` 是本机新建的工作目录名。

```sh
printf '粘贴所有参与者均可写入的 GitHub 项目 URL，然后回车\n'
IFS= read -r demo_origin
git clone "$demo_origin" xfile-demo && cd xfile-demo
```

后续命令都在 `xfile-demo` 根目录运行。XFile 用已有 Git 凭据读取远端公告、写入请求和授权引用，接收端也需具备相应写权限。演练前先确保参与者可向此 fork 推送正常的项目提交。公开源仓库的读取权限适合浏览代码，协同演练使用刚才授权的 fork。

要先试最简单流程，主机 A 可以创建一份普通测试资料，再执行场景一。业务使用时把自己的未跟踪文件放入对应目录即可。

```sh
mkdir -p xfdoc
printf 'Example project data\n' > xfdoc/example.txt
```

### 场景一　主机 A 共享工程资料，主机 B 选择并领取

**主机 A** 把资料放在项目根目录的 `xfdoc/`（或把示例名称改成自己的目录），登记后上线。首次无参数 `link` 自动发布本工作树已登记的可共享目录，默认受众为能写本项目 XFile 请求引用且通过设备密钥验证的设备。

```sh
git xfile add xfdoc &&
git xfile link
```

**主机 B** 完成普通 `git clone` 并进入项目后，执行下面的 `git xfile clone`，在终端选择与主机 A 发布输出一致的名称，再选择 `xfdoc`。传输结束后再复制第二个命令块。`list` 应显示 `ready`，`ls-files` 输出应为空。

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

**主机 A** 将自己的 STEP 文件放到示例路径 `assets/cad/assembly.step`，也可替换为自己的路径。这份文件应独立登记，并位于已公开目录之外。复制下面两行，再粘贴 B 的完整公钥并回车。

```sh
printf '请粘贴主机 B 的 64 位十六进制公钥，然后回车：'
IFS= read -r b_id
```

**主机 A** 在同一终端登记文件，停止当前发布，定向上线。

```sh
file='assets/cad/assembly.step'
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
shasum -a 256 assets/cad/assembly.step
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

只取主机 A 的 `xfdoc`。

```sh
git xfile clone --host=Host-A --dir=xfdoc
```

领取主机 C 提供给 D 的全部条目。

```sh
git xfile clone --host=Host-C --all
```

领取所有在线来源提供给 D 的全部授权条目。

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
git clone --quiet "$origin_url" "$review_root/project-review" &&
cd "$review_root/project-review" &&
git xfile clone --host=Host-A --dir=xfdoc --sealed-only &&
git xfile list --json
```

预期状态为 `sealed`，新工作树内尚无明文 `xfdoc/`。要查看文件时，保持 A 在线，在**主机 D 的同一终端**执行。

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
| `git xfile clone [选项]` | 在当前工作树接收。无参数时选择发布主机及条目。`--host=<别名或IP>` 限定来源，可填公告中的数值 IP。`--dir=<路径>` 取一个目录，同名时用完整路径。`--file=<路径>` 精确匹配独立登记文件的仓库相对路径。`--all` 取所有已获授权的条目，可与 `--host` 组合，与 `--interactive` 及邀请参数互斥。目录、文件、全部三种选择互斥。`--sealed-only` 仅保存已验证的密文，工作树暂不生成明文。 |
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

命令语法与授权范围依据当前源码核对。[内建命令实现](https://github.com/jeq430/git/blob/28e278bd324e3d0464716d3a4cc81eaade53bc00/builtin/xfile.c)
