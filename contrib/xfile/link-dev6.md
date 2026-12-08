# Git XFile 1.4-dev.6 · 用项目 origin 发现协作设备

两台设备各自正常克隆同一个项目，使用包含 dev.6 的 Git。在有文件的设备执行 `git xfile link`，在另一台设备执行 `git xfile clone`。首次 link 选择共享目录，clone 选择来源和目录。发布服务需要在线。Docker 容器和 macOS 宿主各自持有设备身份；流程中无需填写对方的 IP、邀请端口、验证码或协调器地址。

## 1. 实现原理

| 步骤 | 实际动作 | 谁能看到 |
|---|---|---|
| A 登记 | 沿用本机设备身份，读取主机名，默认别名由主机名与公钥短标识组成。打开 TCP 监听器，收集本地地址，向 STUN 观察点查询出口 IP。每次启动生成新的发布代号和随机密钥 | A 能看到本机信息和 STUN 结果。STUN 服务能看到发起探测的网络出口 |
| A 发布 | A 选择已有 XFile 目录的当前快照，向同一 origin 推送加密公告。公告密文含别名、本地及可取得的公网候选地址、实际 TCP 监听端口和目录路径 | 可以读该 Git 引用的人能看到设备公钥、登记时间、对象大小及密文 |
| B 申请 | B 读取公告，用自己的设备私钥和 A 公钥派生密钥。B 替自己推送加密请求，其中绑定本次随机挑战和反向连接候选 | Git 服务器按现有权限处理写请求。能观察引用的人可关联一对设备的公钥 |
| A 授权 | A 校验请求、发布代号、时效、是否持有相应设备私钥及可选设备名单。每次回复绑定 B 本次挑战，获准的 B 才能解开目录公告、校验发布者对清单的承诺 | 读公开仓库本身无法解开目录；默认有权写请求引用且持有对应设备私钥的协作者可加入选定范围 |
| B 选择和传输 | B 从解密清单选择来源、单目录或全部。选定来源在已认证的数据连接中再次检查实时目录。多目录逐个校验和应用，保留现有工作树冲突保护。正向失败会尝试发布端反向连接 | 文件和文件块在授权设备间传输。反向候选可以在菜单出现前开始握手准备 |

Git 远端使用三个引用前缀。它们指向小型二进制 blob，普通项目分支和标签继续保存代码。A 与 B 通过标准 Git 的 ls-remote、fetch 和带期望旧对象 ID 的 push 协商，临时 Git 仓库隔离这些操作。

| 远端引用 | 用途 |
|---|---|
| `refs/xfile/v6/offers/<A公钥>` | 当前发布实例的加密公告 |
| `refs/xfile/v6/requests/<A公钥>/<B公钥>` | B 的本次申请 |
| `refs/xfile/v6/grants/<A公钥>/<B公钥>` | A 给 B 的定向授权或拒绝 |

设备私钥和解锁文件留在各自设备上。目录公告使用会话随机材料加密。请求和授权使用 X25519 派生共享材料，经 HKDF 绑定项目、双方身份及发布实例，使用带认证的加密保护内容。数据通道校验对端的 Noise 身份。在 A 上撤销或重新发布条目之后，旧清单不能读取替换后的新快照。已被 B 保存的内容仍由 B 持有。

公告通常每 60 秒续约，过期阈值为 180 秒。单次发布最多 128 个目录，整个加密记录上限 16 KiB，一次发现快照最多 64 个来源。`link --stop` 停止服务并尝试清理记录；远端无法联系或进程被强行终止时可能留下过期引用。清理引用后 Git 服务仍可能在垃圾回收、备份或日志中保留历史密文。多次续约会增加小型元数据对象。

## 2. 两台设备的前提

- A 和 B 在各自工作树中使用完全相同的 `remote.origin.url` 字符串。两端都用 HTTPS 或都用同一 SSH 拼写。混用 SSH 和 HTTPS 会产生不同的项目绑定。使用单一读写目标；单独指定且不同的 push URL 会被拒绝。
- 两端各有可供后台 Git 使用的凭据，例如已解锁的 SSH agent 或已登录的 HTTPS 凭据助手。Git 服务必须允许对上述命名空间读取、创建、更新和删除。下载公开仓库成功只验证读取权限。
- 首次 `link` 对所选目录授予新的共享范围，即便它最初用 `add --local-only` 登记。授权对象是**能向本项目请求引用写入的设备**。私密目录如仅用于自己的两台电脑，可先在 A 的受保护 Git 配置中固定 B 的完整公钥。该设置是可选的。
- 双方启用 XFile 的 Git 与工作树是两个概念。若未执行安装，在不同仓库运行命令时请使用已编译 Git 的绝对路径。下文的 `git` 指 dev.6 构建。

## 3. 应用补丁与构建

在 Linux、macOS 的 Git 源码工作树使用两种方式之一。先用 `git status --short` 确认需要保留的工作已保存。

**从最新 xfile-dev 或已修复的 dev.5 开始。** 此次交付的远端头为 `24ec8e93a7c3eff781400a4b1ed718446a643da5`，包含 dev.5 和 pwrite 修复。只需一封 dev.6 邮件补丁。

```sh
git clone --branch xfile-dev https://github.com/jeq430/git.git git-xfile-src
cd git-xfile-src
git switch -c test-xfile-dev6 24ec8e93a7c3eff781400a4b1ed718446a643da5
git am /absolute/path/Git-XFile-1.4-dev.6-from-xfile-dev.patch
```

先前手动导入修复的 dev.5 可能显示另一个提交号，例如 `0217dc5e14f2bd454c180cea524255ee588203ab`。若 `git rev-parse 'HEAD^{tree}'` 输出 `93db97937e7097a56b43a87663c95c76ce0cf7d3`，在该工作树新建测试分支后可直接应用同一份单提交补丁。

**只在仍保留旧 dev.4 提交时选择完整补丁。** 此包包含 3 封提交，顺序是 dev.5、停止标记写入检查修复、dev.6。两条路径任选一种。

```sh
git switch -c test-xfile-dev6-from-dev4 b4b4c6e9029e9b8b7b52e90f1aec9c709fe7eb1b
git am /absolute/path/Git-XFile-1.4-dev.6-from-dev4.patch
```

两端分别构建。此处安装到专用前缀，方便与系统 Git 并行测试。macOS 使用原生 ARM64 终端和 Xcode Command Line Tools。

```sh
prefix="$HOME/opt/git-xfile-dev6"
make -j1 prefix="$prefix" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease all
make prefix="$prefix" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease install
export PATH="$prefix/bin:$PATH"
git xfile --version
```

预期输出 `git xfile 1.4-dev.6`。本版沿用 POSIX 线程与套接字实现；Windows 原生数据服务尚未实现。

## 4. Docker Linux 发布，macOS 接收

**A · Docker Linux，在真实项目工作树中执行。** 如已添加过 xfdoc，直接从 list 开始。目录中应有实际要共享且尚未被普通 Git 跟踪的文件。

```sh
git xfile add -- xfdoc
git xfile list
git xfile link
```

在终端输入 xfdoc 对应编号。首次成功会显示后台已上线；保留 A 的容器运行。再次执行裸 link 会复用已选择的快照。脚本中可以用一条明确限定范围的命令代替交互式 link。

```sh
git xfile link --name=Docker --dir=xfdoc
```

**B · macOS，在同一个项目的独立克隆中执行。** 示例适用于 A 的项目 origin 正好也是下面 URL 的情况。

```sh
git clone --branch xfile-dev https://github.com/jeq430/git.git xfile-receiver
cd xfile-receiver
git xfile clone
git xfile list --json
git check-ignore -v xfdoc/
git status --short
```

普通 git clone 负责代码。显式执行 xfile clone 后，在多个来源中选择主机，再选择 xfdoc 或 all；只找到一个来源时会直接显示目录选择。预期 xfdoc 在接收端变为 `ready`，真实文件出现在工作树中，普通索引仍无这些文件。传输前后可分别在 A 运行 `sha256sum xfdoc/实际文件名`，在 B 运行 `shasum -a 256 xfdoc/实际文件名`，对比完整十六进制摘要。

**三个常用选择。** 下列 Docker 是 A 显式设置的别名，保留默认别名时以菜单显示值为准。

```sh
git xfile clone --host=Docker --dir=xfdoc
git xfile clone --host=Docker --all
git xfile clone --all
```

要做三设备测试，在 C 克隆同一项目、添加另一个名字的目录、执行 link。B 的菜单应出现 A 与 C。来自不同发布者的目标路径发生冲突时，选择具体来源。结束后分别在 A、C 的发布工作树执行 `git xfile link --stop`。下次更换范围先停止，再用 `--dir` 或 `--all` 明确选择。

## 5. 公网地址、可达性与失败定位

A 和 B 向观察器发送 STUN Binding 请求，解析与当次事务 ID 匹配的 XOR-MAPPED-ADDRESS。默认观察器为 `stun.cloudflare.com:3478/UDP`。观察器看到的 IP 可能属于 NAT 网关；其返回的 UDP 端口与 XFile 的 TCP 监听端口用途不同。XFile 只取观察到的 IP，通告自己的 TCP 监听端口，使用真实 TCP 与身份握手确认可达性。link 启动时采集地址。公告过期后，仍在运行的发布进程会在恢复连接时重新采集地址。如果网络已经切换而公告仍在按时续约，可以重新启动 link 立即刷新地址。允许在受保护配置用 `xfile.stun=主机:端口` 指定其他观察器，或用 `off` 关闭；无法得到 STUN 回复时仍可使用可达的本地或反向路由。

| 现象 | 判断与处理 |
|---|---|
| GitHub 可 clone，link 发公告失败 | 检查该账号对目标仓库的写权限、后台可用凭据，以及服务器对自定义引用的限制。GitHub 网页分支列表只显示普通分支。A 可用 `git ls-remote --refs origin 'refs/xfile/v6/offers/*'` 进行只读诊断 |
| 能读到公告，B 收不到授权 | 确认 B 也有请求引用写权限、A 的服务在线、两端时钟准确。如 A 配置了设备白名单，核对 B 的完整公钥 |
| A 位于没有映射端口的容器中 | B 先尝试正向路径，A 还能主动拨向 B。只要 B 的监听地址和端口从 A 可达，就有机会通过反向连接传输。macOS 防火墙和 Docker Desktop 的路由策略仍会影响结果 |
| 两端都不能接收入站 TCP | origin 仍可交换元数据；文件传输需要至少一条直达路由或双方可连接的中继。当前 Git 远端模式不实现 ICE、自动端口映射或公共 TURN 中继。已有 dev.5 协调服务的部署可在两端通过受保护配置选用 `xfile.linkBackend=coordinator` 并使用该部署的授权 |
| 希望只给特定设备 | B 用 `git xfile--service identity show` 查看完整公钥；A 用 `git config --global --add xfile.allowedDevice <B的64位十六进制公钥>` 固定设备，再 link。该配置对相应用户的发布生效；可使用 Git 的按目录条件包含配置限定到项目。变更策略后重启并确认范围 |

### 公告过期与授权失败

A 每 60 秒尝试续约，公告有效期为 180 秒。接收端只向持有有效公告的设备发送请求。远端仍显示一条引用，只能证明曾经发布过。两个设备时钟的偏差也会影响判断。

如果 A 的普通 Git 同时报告 `Could not resolve hostname`，系统解析器尚未得到 origin 主机的地址。以 github.com 为例，Docker Linux 中运行 `getent ahosts github.com`；Mac 宿主运行 `dscacheutil -q host -a name github.com`。两者都失败时先恢复宿主网络、VPN 或其 DNS；只有容器失败时检查 Docker 使用的 DNS，在可中断其他工作时重启该容器再测。A 能解析后，用 `git ls-remote --exit-code origin HEAD` 验证 Git 读取，随后用 `git xfile link` 完成真正的公告写入。以上检查不改动项目代码或设备身份。

| B 的提示片段 | 本次操作进行到哪一步 | 如何恢复 |
|---|---|---|
| `publisher announcement expired` | 公告已超时，B 跳过了该来源 | 确认 A 仍在运行、时钟准确。在 A 的原发布工作树运行下面的前台命令 |
| `could not publish the access request` | B 读取公告成功，写入请求失败 | 检查 B 使用的 Git 凭据、远端可达性和自定义请求引用的写权限 |
| `no authenticated grant arrived` | B 写入了请求，等待期间没有收到有效授权 | 检查 A 的前台进程能否读写 origin，两端登记的 origin URL 拼写是否一致 |
| `publisher explicitly denied this device` | A 返回了经过认证的拒绝 | A 核对原有设备授权范围；如使用了设备公钥白名单，核对 B 的公钥 |

在 A 执行 `git xfile link --stop && git xfile link --dir=xfdoc --foreground`。保持终端和容器运行，B 在自己的工作树执行 `git xfile clone`，选择 `xfdoc`。B 的 `git xfile list --json` 应显示 `ready`。修改两个设备上的二进制之后，原后台进程仍使用启动时的版本，需在 A 重启一次 link。

如果 A 的发布进程在临时断网期间仍存活，公告过期后它会暂停传输。连接恢复时，它会核对原来选中的目录快照和远端公告，重新打开监听端口并签发新会话授权。A 已停止、目录已撤销或替换，或者公告已被其他发布进程接管时，需要由发布者决定是否重新上线。主机或容器重启后，需再执行一次 `git xfile link`。

## 6. 验证

在源码根目录运行，所有联网夹具使用本机测试远端或模拟观察器。

```sh
(cd t && sh t7529-xfile.sh -i && sh t5601-clone.sh -i)
python3 contrib/xfile/tests/stun.py t/helper/test-tool
python3 contrib/xfile/tests/git_rendezvous.py "$PWD/git"
python3 contrib/xfile/tests/bulletin_security.py "$PWD/git"
sh contrib/xfile/check.sh "$PWD/git" </dev/null
```

`git_rendezvous.py` 检查独立身份、两个发布端、菜单、单选与全选、实际文件 SHA-256、只读拒绝、范围限制、停止清理和远端对象大小。Linux 夹具还限制接收端的出站 TCP 以验证反向传输，随后限制双方以验证失败反馈。`bulletin_security.py` 检查设备白名单、旧公告、篡改、授权重放与恢复。两台物理设备的跨运营商传输和目标托管平台写权限需要在实际部署上验收。

本次 Linux x86-64 本地验收另外生成了一个 212 MiB（222,298,112 字节）的合成文件，用独立身份和全新接收工作树执行 `git xfile clone --dir=xfdoc`。接收用时 12.991 秒，两端 SHA-256 均为 `c85167ed9e619edda67346e64e2bf2af51e0b3721fbf1b22effd63b61b0b2391`。这次短会话的裸仓库新增 3 个 blob，逻辑长度合计 329 字节；这个数值未计 Git 协议开销、对象包装、后续续约或托管平台日志。

协议参考：[STUN RFC 8489](https://www.rfc-editor.org/rfc/rfc8489)、[Cloudflare STUN 服务地址](https://developers.cloudflare.com/realtime/turn/)、[Git push 引用与 lease](https://git-scm.com/docs/git-push)。
