# Git XFile 1.4-dev.5 项目设备发现与同步

基线是 `https://github.com/jeq430/git.git` 的 `xfile-dev` 提交 `b4b4c6e9029e9b8b7b52e90f1aec9c709fe7eb1b`。日常操作只有两个入口。发布者在项目里运行 `git xfile link` 上线，接收者在同一项目里运行 `git xfile clone` 选择内容。每台工作站、虚拟机、容器都使用独立设备密钥。程序根据连接是否可达选择路径。

## 使用前提

项目运维部署一台双方能主动连接的协调服务器，并通过受信渠道把该项目的入组凭据分发给允许参加的设备。Linux 与 macOS 的日常运行使用 Git 内建 C 代码、套接字和 POSIX 线程。可继续使用现有 GitHub、GitLab 或自建仓库托管普通代码。给 Git 客户端打补丁不会在 GitHub 上开通协调服务。

dev.5 的授权单位是项目设备组，也保留 dev.4 已有的单设备授权。持有项目凭据、拥有本机设备密钥的节点可以领取发布者显式向组开放的目录。能读取 Git 仓库本身没有这个权限。项目凭据适合通过组织设备管理、系统镜像首次启动的秘密注入或已有的受信渠道分发。每台机器独立生成自己的 XFile 设备身份，避免复制含已初始化身份的镜像。本版本没有接入 GitHub OAuth，也不在匿名安装后推断用户账户归属。

## 一次部署，由项目管理员执行

### 1. 安装补丁和编译

将交付的补丁保存到当前目录，然后执行下列命令。已下载仓库时可从 `cd git` 开始，并先把 `patch_file` 设置为补丁的绝对路径。

```sh
patch_file="$PWD/Git-XFile-1.4-dev.5.patch"
git clone --branch xfile-dev https://github.com/jeq430/git.git git
cd git
git fetch origin xfile-dev
git switch -c xfile-dev5-test b4b4c6e9029e9b8b7b52e90f1aec9c709fe7eb1b
git am "$patch_file"

prefix="$HOME/.local/opt/git-xfile-dev5"
make -j2 prefix="$prefix" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease all
make prefix="$prefix" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease install
export PATH="$prefix/bin:$PATH"
git xfile --version
```

预期版本是 `git xfile 1.4-dev.5`。协调服务器、发布端和需要新流程的接收端均使用这个版本。已安装 dev.4 的设备保留原有设备身份和工作树。`NO_PTHREADS` 构建和 Windows 原生服务不在本版本的服务支持范围内。

### 2. 初始化并运行项目协调服务

在协调服务器的**专用操作系统账户**下执行。将示例域名换成真实 DNS 名或可达 IP。一个协调服务账户/状态目录对应一个项目组，监听端口应允许来自成员设备的出站连接到达。支持数字 IPv4、DNS 名及方括号形式的 IPv6 地址。

```sh
umask 077
mkdir -p "$HOME/xfile-provisioning"
chmod 700 "$HOME/xfile-provisioning"

git xfile--service hub init \
  --origin=https://github.com/jeq430/git.git \
  --endpoint=tcp:xfile.example.org:7443 \
  --bundle="$HOME/xfile-provisioning/project.bundle"

git xfile--service hub run --listen=tcp:0.0.0.0:7443
```

`init` 输出设备管理系统可采用的文件名，形如 `<64位项目标识>.bundle`。监听命令在前台持续运行，可以由系统服务管理器托管。`7443` 承载原生 XFile TCP/Noise 协议；配置网络入口时使用 TCP 透传。初始导出包含设备组的秘密，交付设备后将原件保存在可信的凭据管理位置。运行中的协调服务使用密封保存的派生准入校验值和服务自己的私钥。只有原始部署凭据能够生成端到端的组成员证明。保留导出原件的管理员仍有组成员权限。

### 3. 让客户端自动找到服务

推荐**由组织统一下发**。用用户身份权限将相同的设备组凭据安装到每个获准账户。目录由该用户拥有、权限 0700，文件由同一用户拥有、权限 0600。默认路径如下。

```text
~/.config/git/xfile/<hub init 输出的文件名>
```

设置过 `XDG_CONFIG_HOME` 的账户使用 `$XDG_CONFIG_HOME/git/xfile/`。程序根据当前项目配置的原始 `remote.origin.url` 自动计算 SHA-256 选择凭据，无需用户输入地址。HTTPS、SSH 写法和有无 `.git` 后缀对应不同标识，团队应统一 clone URL。普通受版本控制的文件和仓库本地 Git 配置均不能指定协调服务器公钥或导入凭据。

没有设备管理系统时，管理员也可以给授权用户分发独立的 0600 文件，然后在该账户下做一次导入。

```sh
git xfile--service hub enroll --bundle="$HOME/xfile-provisioning/project.bundle"
```

导入的配置在设备私有状态中加密保存。重复导入相同配置是幂等操作，已有不同配置会报告冲突。导入记录优先于标准目录中的托管配置。凭据属于共享组秘密，泄露后的组轮换需要重新部署；本版本没有按单个设备吊销这份共享凭据的管理接口。既有的逐设备目录授权仍按设备公钥检查。

## 日常使用

### A 发布，B 领取

A 与 B 先用同一 URL 正常克隆项目，然后在各自项目根目录操作。

```sh
# A 将已有工作目录登记到本机 XFile
git xfile add -- xfdoc

# 首次运行时选择本次向设备组开放的已登记目录
git xfile link
```

首次交互式 `link` 可选一个目录、输入 `all`，或直接回车沿用已有逐设备授权。非交互首次执行且未指定范围时只使用已有逐设备授权。公开范围可用命令一次指定，例如 `git xfile link --name=Alpha --dir=xfdoc`。历史 `--local-only` 目录在被显式选中之前不会因入组而公开。只登记单文件的老流程继续可用，dev.5 的项目选择菜单列举目录。

默认 `link` 在后台供数，当前账号运行时重复执行无参数 `link` 不会启动第二份服务。关闭终端后服务继续运行。主机重启或用户环境终止后，回到该工作树再运行 `git xfile link` 恢复；也可用 `git xfile link --foreground` 交给系统服务管理器。一个设备在同一组同时只从一个工作树发布。目录选择绑定到此次发布的不可变版本。内容更新、权限更改、到期或撤回后，根据提示重新选择当前版本。

```sh
# B，选择某一来源，然后选目录编号或 all；
# 也能在来源菜单直接输入 all，领取所有在线来源的授权目录
git xfile clone
git xfile list
```

| B 需要的内容 | 等效脚本命令 |
|---|---|
| 某一台主机的某个目录 | `git xfile clone --host=Alpha --dir=xfdoc` |
| 某一台主机的所有授权目录 | `git xfile clone --host=Alpha --all` |
| 所有在线主机的所有授权目录 | `git xfile clone --all` |

B 成功领取后本地状态显示 `ready`。`git ls-files -- xfdoc/` 应为空。多个主机的目标同名、大小写或规范化等价、存在父子目录冲突时，批量模式先退出并提示冲突，用户可以改选单个来源。重名主机可按交互菜单中的设备公钥区分。`--all` 以本次在线快照为范围；一个来源在传输中掉线会报告失败和已完成数量。不同目录依次完成，重新执行可利用已有缓存。该操作同步发布的快照，保留接收端本地修改冲突的检查。

```sh
# A 停止后台发布。之后可指定新的范围重新上线
git xfile link --stop
git xfile link --name=Alpha --all
```

## link 提交与缓存的信息

| 信息 | 来源、去向和用途 |
|---|---|
| 设备公钥 | 每台设备的本机私钥证明自己持有该公钥。协调服务据此区分在线设备和定向连接。 |
| 项目上下文与准入证明 | 精确 origin 在本机选取入组配置；控制会话绑定工作区和已固定的协调服务公钥。通过加密控制通道发送项目组派生准入值。 |
| 设备显示名 | 可用 `--name` 指定；默认使用主机名与设备公钥后缀。成员选择主机时可见。 |
| 路由候选 | 节点可提交临时 TCP 监听端口和本机出站连接使用的私有地址候选；协调服务独立观察连接的源 IP。私有候选只返回给观察到相同出口地址的成员。 |
| 在线状态 | 协调服务在内存中保存待匹配的出站套接字、相应设备和租约。等待租约为 45 秒，发布进程会重新登记；断开连接和服务重启会清理旧记录。 |
| 目录授权、目录名、清单、摘要和文件 | 发布范围留在发布者本地。B 与 A 相互验证设备身份及组成员证明，然后向 A 获取获准的目录清单，校验后接收数据。Git 远端没有新增心跳提交、目录索引或文件对象。中继路径经过协调服务的是端到端加密流量。 |

## 广域网如何获取公网 IP

1. A 向已配置的协调服务建立出站 TCP 连接。服务使用 `getpeername()` 取得**这次连接在服务端看到的源 IP**。A 可以另用 `getsockname()` 取得本地出站接口地址，并申报为文件接收连接动态监听的端口。
2. B 查询经过认证的设备列表。程序只在符合条件的本地子网尝试私有候选，也尝试“服务端观察地址＋A 的监听端口”。每一条候选都需要实际连通，并通过固定对端公钥的加密握手和组成员证明。
3. NAT、运营商级 NAT 或防火墙可能使观察到的公网出口 IP 无法接受入站连接。A 发起出站连接的公网**源端口**也不等于 A 的服务监听端口。直连失败时，B 会自动向同一协调服务建立出站连接，与 A 的出站通道匹配后继续首次配对、获取清单和数据传输。两端都不需要路由器转发规则或 Docker 端口映射。

不需要第三方查 IP 网站。dev.5 使用原生 TCP 直连尝试与双端出站中继，未实现 STUN、ICE、UDP 打洞或 UPnP。服务器在代理或网关后时实际观察到的地址取决于部署拓扑。中继需要可用出口带宽；端到端加密不能隐藏连接时间和流量大小。托管模式下即使两台设备在一台物理机上，也需要可达的项目协调服务来完成本次发现；可以将该服务部署在内网。

## 验证与故障定位

```sh
# 在应用补丁并编译的 Git 源码根目录
(cd t && sh t7529-xfile.sh -i)
python3 contrib/xfile/tests/link.py "$PWD/git"

# Linux 专项。仅测试进程拒绝直连，验证默认选路自动回退
python3 contrib/xfile/tests/link.py "$PWD/git" --outbound-only
sh contrib/xfile/check.sh "$PWD/git" </dev/null
```

| 现象 | 检查重点 |
|---|---|
| 无入组配置，exit 4 | 检查 IT 下发位置、属主和权限，核对部署端使用的项目 URL。无需手工查询对端 IP。 |
| B 找不到来源，exit 5 | 确认 A 的 `link` 仍在线且服务器可达，确认所请求的目录仍在有效共享范围内。 |
| 目录冲突或选择不唯一，exit 8 | 用交互菜单挑选一个设备、一个目录，或显式指定唯一来源。 |
| 网络只能出站 | 允许设备连项目协调服务的 TCP 端口，A 和 B 保持在线。能够访问 GitHub HTTPS 与能够访问项目协调服务属于两条不同的路由。 |
| 希望强制验证中继 | 测试账户可设置 `git config --global xfile.linkDirect false`，重新运行测试。用 `git config --global --unset xfile.linkDirect` 恢复默认自动选路。 |

真实部署验收建议使用两种网络。第一轮让同一局域网的节点验证直连。第二轮使用不同网络中的新设备身份，只允许向协调服务出站，运行相同的 A/B 命令，比对目录内文件 SHA-256，并验证无凭据的第三台设备无法列举目录。macOS M1 与 Docker Linux ARM64 的物理网络结果应单独记录。
