# Git XFile 1.4-dev.7 开发设计
**评审基线**　2026-12-08，`jeq430/git` 的 `xfile-dev` 提交 `4eb5eb770a0ab88a9a3515b55163f55d3e88af96`，已包含 dev.6 公告续约与授权诊断修复。本迭代交付一封增量补丁。适用对象为实现者、测试人员和使用 XFile 的项目成员。

## 1　用户要完成什么

InkMind 的代码通过普通 Git 协作。装配 STEP、临时构建产物或少数设备才需要的标定文件，按工作树中的原路径传给有权限的设备。项目成员可以重新克隆代码，再按需取回资料。发布者决定哪些快照公开到项目、哪些只给一台设备。文件正文留在设备之间，Git 远端只承担发现和授权的小型元数据。

| 用户 | 想完成的事 | 成功的标志 |
|---|---|---|
| 开发者的 Mac 与 Linux 工作机 | 共享一个或多个已登记目录，不抄地址、不配端口 | A 两条命令上线，B 一条命令看到可选目录，接收条目为 `ready` |
| 项目的结构工程师与指定同事 | 发送独立 STEP 文件，只让对方设备读取 | 同项目第三台有写权限的设备也看不到文件名，B 收到的 SHA-256 与 A 一致 |
| 临时试验或含私密材料的开发者 | 只在本机存一份快照。更新或停止共享 | 普通裸 link 排除私有条目。撤销后新请求无法再取得旧快照，原工作文件保留 |

**产品语义。** “公开”默认覆盖能对本项目 XFile 请求引用写入且完成设备密钥认证的设备。管理员可用受保护的设备公钥名单进一步收窄。“同步”指发布不可变快照、接收方按需拉取。当前每次更新需要显式刷新，接收方的独立改动可能产生冲突。一般协作只需要已经可用的项目 Git 凭据，无须设置 XFILE 环境变量或手工创建设备密钥。

## 2　用户操作契约

### 2.1　日常目录共享

在同一项目的两个工作树运行。以下用 `git` 指已安装的 XFile Git，源码内测试可换成 `./git`。

```sh
# A，首次登记可共享目录。此步只改本机
git xfile add xfdoc
git xfile link

# B，按提示选择主机和目录
git xfile clone
git xfile list --json
```

A 首次裸 link 自动选中符合条件的目录并启动后台服务。B 菜单只显示其成功取得授权的来源。普通代码仍用 git clone/pull。若 A 增加新目录或更改了内容，执行 add 生成新快照，然后停止并重新启动 link。自动模式重新收集符合条件的目录。A 正在运行 link 时，再次裸 link 复用当前服务。重启电脑或容器后，仍需再运行一次 link。

### 2.2　将一个文件交给指定设备

B 在自己的工作树运行 `git xfile id`，将完整 64 位十六进制公钥通过已确认身份的渠道交给 A。这是公开标识，私钥和解锁材料都保存在 B。已有可信配对时，也可使用该工作树记录的设备别名。

```sh
# A，示例为单独登记的文件，路径可包含空格
B_ID='在此粘贴已核对的接收设备完整公钥'
file='design/md/EVT/CAD/InkMind_Assy_EVT_A01.step'
git xfile add --local-only -- "$file"
# 如果本工作树正在共享目录，先执行 git xfile link --stop
git xfile link --file="$file" --to="$B_ID"

# B，新工作树可直接指名文件
git xfile clone --file='design/md/EVT/CAD/InkMind_Assy_EVT_A01.step'
```

B 也可执行裸 clone 并在菜单选择文件。如果本工作树已有旧式配对，显式 `clone --file` 保留原配对取回路径。要取本次 Git 公告中的文件，使用裸 clone。接收端按授权的完整文件路径匹配。一个设备在同一项目同时仅运行一份发布。定向服务停止后，原先的目录发布选择仍可复用。

目录共享包含整份目录快照。若机密文件在已共享的父目录内，应调整项目的共享边界后再发布。父子路径不能登记成相互重叠的两份条目。给文件另发一次定向授权也不能收回此前对整个目录的授权。

### 2.3　默认、显式与升级

| 操作或原状态 | 裸 link 的实际行为 |
|---|---|
| dev.7 首次用普通 add 登记一个目录 | 加入自动发布候选。只发布已登记的本机快照 |
| 单文件、`--local-only`、`--to`、指定代理、收到的条目、过期条目 | 不自动发布。对原记录做普通 add 保留原有隐私选择 |
| 以前明确使用 `link --dir` 或 `link --all` | 复用当时的选定快照。快照变更或被撤销时提示重新选择。明确切回自动范围使用 `link --auto` |
| 旧 dev.6 记录，未保存过发布选择 | 普通 add 与 local-only 的文件格式相同。保守排除。用 `link --dir=xfdoc` 可明确授权该目录 |
| 管理员更换设备名单 | 有前次策略记录时，裸重启要求明确确认新范围。定向文件的目标仍须满足当前管理员名单 |
| 显式 `link --all` | **授权所有当前有效的本机目录快照，包括以前登记为本地或定向的目录。** 日常自动分享用裸 link。`clone --all` 只获取接收者已获授权的范围 |

`git xfile list` 的 `published` 说明本机已经登记快照。是否在线还取决于 link。诊断上线可运行 `git xfile link --dir=xfdoc --foreground`。用 `git xfile link --stop` 停服务，`git xfile del -- xfdoc` 撤销登记，`git xfile clean` 清除本工作树的登记。已接收的明文由接收者控制。查常用例子运行 `git xfile -h`，完整语法运行 `git xfile --help-all`。

**发布失败后的选择。** Git-origin 公告写入成功且本地传输进程就绪后，发布端才将接收设备策略和目录选择一起原子保存。例如，先仅共享 `xfdoc`，后尝试 `link --all` 时远端拒绝写入。修好网络或凭据后再次执行裸 link，仍只共享原先成功发布的 `xfdoc`。前台和后台采用相同顺序。

**撤销后的新请求。** 公告中的条目名称共用一把目录清单密钥。发布端在给新请求签发这把密钥前、正常续约时、超时重新上线时，依据本机经过认证的记录核验整份快照选择。如果其中一项已经变更、过期或被撤销，新的请求无法凭旧清单取得名称或下载文件。重新启动 link 可发布当前有效的范围。已发出的清单密钥或已接收的文件可能继续由原接收者持有。正在签发的授权与并发撤销以发布端的权限检查时刻为界。

## 3　实现与兼容

| 代码入口 | 本次变更与约束 |
|---|---|
| `builtin/xfile.c` | 简短帮助先区分发布端与接收端。`id` 复用已有设备身份查询。定向 link 同时要求一个文件和一个接收者。核对完整公钥或当前配对别名，与管理员名单求交。裸 clone 保留交互选择 |
| `xfile/xfvault.c` | 在认证的本地所有者记录中区分可自动共享目录。新标记为 XVM3。旧 XVM1/XVM2 不推断为公开。权限变化推进条目 epoch。实时读取时再检查来源、种类、快照及接收公钥 |
| `xfile/xflink-service.c` | 自动选择在启动时收集。显式选择保存不可变快照标识。按接收设备策略隔离当前范围。定向单文件只对本次服务生效 |
| `xfile/xfbulletin.c`、`xfpeer.c`、`xfrpublish.c` | 目录公告维持 dev.6 编码。单文件使用独立的类型标记，目录与单文件按种类、发布者和完整路径匹配。数据连接再读取实时清单。文件授权绑定到一个接收者。沿用已验证的正向和反向 TCP 路径 |
| `Documentation/git-xfile.adoc`、`contrib/xfile/tests/`、`t/t7529-xfile.sh` | 手册、帮助、升级、三设备权限、目录和文件选择及工作树保护的回归入口。产品端使用本分支已有 C 实现与 Git 能力。本次未引入第三方运行时，Python 用于测试 |

**方向性兼容。** 混合版本可交换目录。接收 Git-origin 定向单文件需要 dev.7。旧客户端对新单文件类型拒绝，不落盘。对于同一台机器的本地状态，dev.7 可读原有记录。写入 XVM3 后再使用 dev.6 访问该保险库会失败。升级前备份工作文件、私有状态和对应的密钥恢复材料。需要回滚时使用一致的升级前备份，或另开隔离环境验证。只切换可执行文件无法把新记录转换成旧格式。

## 4　网络、空间与性能

Git origin 上的 offers、requests、grants 负责公告、请求和授权。两端需要一致的 origin URL 绑定和可用的非交互 Git 读写凭据。获得授权后使用经身份认证的数据通道正向或反向传输。STUN 所见的是网络出口。双方均禁止入站 TCP 时，Git-origin 模式缺少公共自动中继。已有独立部署的协调器／中继有单独的准入流程。

基线链路约每 60 秒续约，公告有效期 180 秒。前一轮 live-grants 已加入短暂 DNS 故障的有限只读重试、过期公告诊断及存活发布进程恢复。用户提供的 Docker→Mac 实测使用 `reverse direct`，通过源端普通文件清单核验了 `xfdoc/Git-XFile-1.4-dev.2-Linux-x86_64.tar.gz`。该次实测发生在安装 live-grants 之前。它验证了这个拓扑和文件，吞吐、跨运营商、目录额外条目和新版断网恢复需单独测量。

| 低存储观测点 | 本地裸 origin 中的实测基线 |
|---|---|
| Linux 双设备、8,388,609 字节随机文件，同版本源树 dev.6 | add 新增 0 个远端对象。首次 link 新增 1 个元数据 blob，逻辑长度 123 B |
| 接收授权并完成下载 | 新增对象累计 3 个、347 B。B 为 ready，SHA-256 一致，普通分支与标签不变 |
| 观察一次空闲续约，再 stop | 续约后累计 4 个、470 B、1 条活动引用。stop 后活动引用为 0，4 个对象仍存在 |
| dev.7 单文件定向、Linux x86-64 回环，212 MiB 合成样本 | 登记 8.251 秒，B 冷接收 11.830 秒（约 17.92 MiB/s，含授权）。两端 SHA-256 一致。接收后，在该独立空裸仓库测得 3 个元数据 blob，共 375 B，最大 151 B |

以上统计基于裸仓库全部对象，单位为对象逻辑长度。托管配额、pack 字节、网络流量和本地保险库各需分别测量。发布者和接收者可同时占用工作文件、加密快照以及临时空间。当前 add 读取源数据做快照与一致性复核。大目录只改一个文件时仍有整目录成本。同版本断点续传、认证缓存复用与跨版本块级增量是不同的性能项目。

## 5　应用、构建与真机复验

在每台机器的 Git 源码根目录运行。本机已有基线且工作树干净时可直接应用。新验证工作树示例如下。

```sh
git clone -b xfile-dev https://github.com/jeq430/git.git git-xfile-verify
cd git-xfile-verify
git switch -c verify-xfile-dev7 4eb5eb770a0ab88a9a3515b55163f55d3e88af96
git am /absolute/path/Git-XFile-1.4-dev.7.patch
make -j1 DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease all
./git xfile --version
./git xfile -h
(cd t && sh t7529-xfile.sh -i)
sh contrib/xfile/check.sh "$PWD/git" </dev/null
```

要验证正式安装，使用同一前缀编译并安装，再以绝对路径调用安装的程序，避免从 PATH 取到系统 Git。

```sh
xf_prefix="$HOME/.local/opt/git-xfile"
make -j1 prefix="$xf_prefix" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease all
make prefix="$xf_prefix" DEVELOPER=1 NO_RUST=YesPlease NO_GETTEXT=YesPlease install
"$xf_prefix/bin/git" xfile --version
"$xf_prefix/bin/git" xfile -h
```

在你已有的 Docker A 与 Mac B 上，先停止 A 上运行的旧服务。用新登记且未被 Git 跟踪的目录验证首次裸 link。另在原工作树复验已保存的 xfdoc 选择。B 核对 `ready`、文件集合和逐文件 SHA-256。然后按第 2.2 节增加第三台同仓写者 C，分别验证 B 成功、C 被拒绝。普通 clone 仍按原 Git 流程取代码，显式 XFile clone 完成这里测试的传输。

[本次验证、后续迭代与发布门槛](dev7-validation.md)。

## 6　核对依据

- 本次补丁的父提交包含已合并的 live-grants 修复。[jeq430/git 基线源码](https://github.com/jeq430/git/commit/4eb5eb770a0ab88a9a3515b55163f55d3e88af96)
- 核对已跟踪文件、工作树忽略规则及删除引用后的空间回收。[Git ignore 文档](https://git-scm.com/docs/gitignore) · [Git gc 文档](https://git-scm.com/docs/git-gc)
- STUN 返回服务端观察到的传输地址，端到端 TCP 可达性需通过连接尝试验证。[RFC 8489](https://www.rfc-editor.org/rfc/rfc8489.html)
