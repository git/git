# Git XFile 1.4-dev.7 迭代改进与验收清单

基线为 `jeq430/git:xfile-dev@4eb5eb770a0ab88a9a3515b55163f55d3e88af96`。本清单记录已有证据、本轮改动和下一轮验收条件。带数值的未来门槛用于验收，不代表已取得的成绩。

## 一　本轮交付

| 编号 | 变更 | 可复验结果 |
|---|---|---|
| D01 | 用三条命令完成 A 登记、A 上线、B 选取 | `t/t7529-xfile.sh` 检查简短帮助直接呈现两端用法，`--help-all` 提供进阶参数。`automatic_link.py` 使用隔离的 HOME、设备身份和工作树验证首次裸 link 没有交互提示 |
| D02 | 自动范围只包含符合条件的新登记目录 | 覆盖新普通目录、显式本地、定向登记、单文件、过期、接收条目各自的规则。对旧记录保守处理。回归包含嵌套登记冲突、撤销当前自动授权、重启收集新目录、保存的窄范围、变更管理员名单 |
| D03 | Git origin 向一台已核对的设备定向发布一个文件 | `directed_file.py` 在 A、B、C 三个身份下验证。B 能取精确路径、第三个同仓写者 C 被拒绝、不能通过父目录或兄弟名扩大范围。B 为 ready、未跟踪，文件 SHA-256 一致，远端不存在源文件 Git blob |
| D04 | 保留旧目录协议与既有设备身份 | Linux 上 dev.6 A→dev.7 B、dev.7 A→dev.6 B 两个方向分别传输 4,194,311 字节，内容一致。旧 B 获取新型单文件返回 5，未留下文件、缓存或订阅。带 XVM3 的本机状态降级读取返回 6 |
| D05 | 随定制 Git 的安装与原位升级 | Linux x86-64 使用不同前缀安装运行，再验证 dev.6→dev.7 同前缀覆盖。已安装的 Git 可执行 XFile。既有公钥、本地登记和明确发布的窄范围保留，私有目录未被带出 |
| D06 | 量化一次大文件传输 | Linux x86-64 回环、临时裸 origin。212 MiB（222,298,112 B）合成文件，53 个内容不同的 4 MiB 块。登记 8.251 秒，冷接收 11.830 秒。SHA-256 为 `7689342e57442469fad373f15e13b5c15d2853f0c901224b81144b4db453bc8a`。完成时 origin 仅有 3 个元数据 blob，共 375 B 逻辑内容。真实 WAN 吞吐按 P1-02 独立验收 |
| D07 | 多文件工作树、空目录和重复领取 | 同一台 Linux 上两个隔离的 HOME 和设备身份，用日常三条命令传输带中文和空格的路径。3 个普通文件共 6,291,510 B、两个空子目录。重复 clone 后逐文件 SHA-256 一致，两端索引均无 xfdoc、状态干净。裸 origin 的 main 与标签 v0 的 OID 不变，三个正文 blob 均不在 origin。首次领取相对基线新增 3 个元数据对象共 347 B，第二次后累计 5 个、571 B |

Linux x86-64 另使用官方 Unicode 15.1 的 NormalizationTest 与 CaseFolding 数据运行 `unicode_paths.py --ucd`，通过 19,074 行规范化测试与 1,530 项全量大小写折叠。原生 Git 回归 `t7529` 包含 10 项。当前测试容器禁止 Unix 域监听套接字，Unix 监听器重启用例需在允许该能力的 Linux 或 macOS 主机补测。

另有两项针对授权变更的回归。

- **旧公告。** 先发布目录，再撤销目录或等到条目过期。另一路径在定向发布后将同一文件替换并重新登记。一台此前从未取过清单的设备发起新请求，发布端只返还拒绝记录，不交付旧清单密钥。`bulletin_security.py` 检查公告层的授权，从而能区分“没写入文件”和“没取得名称”。
- **发布失败。** 先仅发布一个目录，随后让同一 origin 拒绝写入，再尝试显式扩大到所有目录。前台、后台分别测试。恢复可写后裸 link 应继续沿用先前成功的窄范围。`automatic_link.py` 同时模拟本地状态文件锁定，检查没有残留的活动公告或扩大授权。

## 二　场景矩阵

| 场景 | 当前证据 | 剩余动作和通过条件 |
|---|---|---|
| Docker Linux A → Mac M1 B，反向直连 | 用户已用 dev.6 在真机选择 xfdoc 并逐文件核验一个归档。输出为 reverse direct。发生在 live-grants 补丁之前 | 两台升级 dev.7，用同一个 xfdoc 复验，再增加一份全新普通目录，记录路由、完整文件清单和 SHA-256 |
| 独立局域网、独立广域网、换网 | 本地自动化覆盖直接、反向及双端不可达。Docker 同宿主不等于两个独立上网出口 | 两个真实网络、交换发布方向。分别阻断一个方向，再阻断两个方向。可达时内容一致，不可达时指出原因且无半成品 |
| A 的 DNS 暂时失败、凭据失效、主机休眠 | 隔离测试覆盖 DNS、过期公告、恢复后签发新授权与显式停止 | 真机断网超过 180 秒再恢复。验证同一存活服务重获连接。另测容器重启须手动 link。撤销后保持拒绝 |
| 单文件给 B，同项目 C、只读 D 同时在线 | Linux 三设备和不可写请求引用的隔离测试 | 在实际 GitHub/GitLab 测写权限、分支保护与自定义 refs 策略。B 成功、C 无文件名和明文、D 无法提交请求。日志不含凭据 |
| 多来源同名、路径冲突、重复 clone | 现有夹具覆盖源冲突和脏目标保护 | 两台发布端有同名目录，预置已改文件，选择具体来源再重试。记录退出码。禁止覆盖接收端未确认的修改 |
| 磁盘不足、USB 卷或不同文件系统 | 原子落盘、缓存保护有本地覆盖。外置卷可能需选择保险库位置 | 分别填满快照、下载、应用阶段的目标卷。工作树完整、可重试。量化本地峰值和实际回收 |
| Linux、macOS、Windows 安装 | 本轮 Linux 原生安装、覆盖升级已验证。用户提供旧版本 ARM64 案例。Windows 现有路径为 WSL 2 发行版内的 Linux Git | 实机测 macOS ARM64 登录钥匙串拒绝/恢复、Linux ARM64 安装升级。Windows 原生 git.exe 数据服务仍待开发。WSL 2 验收单列 |
| 超大文件、长路径、多文件目录 | 存储代码限制单文件 64 GiB、目录正文 100 GiB、约 10 万条目及 16 MiB 清单。一次公告最多 128 个目录，16 KiB 报文上限可能先触发 | 在边界前后做稀疏文件与长路径用例，超限在发布前给出可操作错误。InkMind 真实 CAD 与合成同尺寸样本分别记录 |

## 三　后续迭代顺序

| 优先级 / 编号 | 要解决的问题 | 实现方向 | 关闭条件 |
|---|---|---|---|
| P0-01 授权回归 | 默认公开与私有资料在同一项目共存。旧命令 `link --all` 仍可明确扩大共享范围 | 固定 A 发布、B 获准、C 有仓库写权但未获准、D 只读。覆盖授权、撤销、过期、旧会话及重放。给显式扩大范围的命令设计可预览的接收人和条目列表 | 每种拒绝都不生成工作文件。未授权者看不到私有路径。发布端能识别哪次操作会纳入本地专用目录。已取得的明文明确标为不可召回 |
| P0-02 真实发布验收 | 当前成功主要来自经典拓扑及 Linux 夹具 | 用安装版在 Linux ARM64、Mac M1 做同仓双向。用真实 STEP、含空格和中文名、空目录、多文件、预置额外文件 | 对照路径集合、类型、逐文件 SHA-256、ready、忽略和索引。记录 A/B 版本、基线与路由 |
| P0-03 升级与恢复 | 老版本无法区分历史隐私意图。新状态不能直接降级 | 加入实际安装包升级、身份恢复、状态备份与还原、恢复时原工作树和原设备凭据匹配检查 | 当前令牌／身份稳定，私有项零扩权。已有明确范围可重开。降级预检识别不可读状态 |
| P0-04 安全评审 | 协议与本地密钥保护影响能否发布给真实团队 | 独立审阅密钥验证、临时对象与权限、目录穿越/链接拒绝、日志脱敏、并发撤销、端到端加密边界 | 关键缺陷关闭。在只读、拒绝、断网、重启下均保持同一授权范围 |
| P1-01 存储预算 | 续约只写小对象，但长时间上线仍可能累积。本地也可能保留多份大文件 | 连续 24 小时测 1/10 个发布端。统计所有 refs、不可达对象、pack、后台请求、源/目标保险库。比较续约调整与协议兼容性 | 远端无文件正文与文件块。把活动与历史对象、逻辑与物理空间分别报告。给出每设备每天的增量和保留期 |
| P1-02 速度与增量 | 大目录变更可能重读整个目录并重新生成快照。现有断点续传只复用同版本有效范围 | 冷取、暖缓存、同版本断点和仅改一个文件分别测量。先定位 add 二次扫描、目录打包和数据链路各自耗时，再决定是否引入跨版本块索引 | 对 212 MiB 与 1 GiB 样本，分别记录网络环境、基准可用吞吐、WAN 字节、峰值 RSS 与临时磁盘。每组至少 20 次，给出 p50/p95 和基线回归比例 |
| P1-03 长时在线体验 | 用户容易将“已登记”理解成“对端可见”。服务运行时不会自动加入新快照 | 优先增加只读状态展示（当前服务、范围、接收人、续约年龄）。再设计显式刷新，保留已撤销范围 | 本机无网时也能区分已登记/已上线/公告陈旧。一次正常重试可恢复，锁竞争时提示下一步 |
| P1-04 双 NAT 与企业网络 | 双方都没有可接收入站的 TCP 路径时，标准 Git origin 无法承载当前 P2P 传输 | 评估可选已验证中继和自动回退，区分控制元数据、文件端到端密文及流量成本 | 双 TCP 不可达时终止有界、无半成品。需要中继的模式必须实测 ACL、加密、流量和运营成本 |
| P2-01 跨平台和标准源 | Windows 原生数据服务、上游发布及各发行渠道仍未完成 | 建立 Win32 文件 ACL、安全文件打开、套接字和进程生命周期适配。完善 Make/Meson、签名包及上游评审 | Windows 原生完成 A/B 正反向、落盘与撤销。Linux/macOS/Windows 使用目标安装包零 XFILE 变量完成首用。各标准源按真实可取得的发布版本逐个验收 |

P0 是启用广泛真实数据协作前的门槛。若发布声明包含原生 Windows，P2-01 同样是该平台的放行条件。P1 主要决定运营成本和规模化体验。Git 上游合并、Windows 安装器、Homebrew 和 Linux 发行包分别有自己的发布周期。当前补丁仅针对 XFile 分支。

## 四　复测与证据记录

```sh
# 在 dev.7 源码树运行。可选旧版参数请指向留存的 dev.6 可执行文件
(cd t && sh t7529-xfile.sh -i)
python3 contrib/xfile/tests/automatic_link.py "$PWD/git" --legacy-git /absolute/path/to/dev6/git
python3 contrib/xfile/tests/directed_file.py "$PWD/git" /absolute/path/to/dev6/git
sh contrib/xfile/check.sh "$PWD/git" </dev/null
```

- 低空间实验使用隔离的临时裸 origin，采样 `git for-each-ref`、`git cat-file --batch-all-objects --batch-check`、`git count-objects -vH`。同时比对普通 refs 和目标内容 blob ID。无需在实际项目强制回收对象。
- 真机接收前后记录源端与目标的相对路径、文件种类、大小和 SHA-256。接收端额外文件、空目录和执行位分别核查。单份 `shasum -c` 清单只能覆盖源清单中列出的普通文件。
- 用真实 InkMind CAD 验收时同步 `design/md/EVT/CAD/InkMind_Assy_EVT_A01.step`。以前发给远端的普通 Git 历史仍需按项目历史管理。使用系统 Git、IDE 或其他客户端时，应验证其自身的强制暂存和清理行为。XFile 的加强保护位于定制 Git 内建命令中。
- 每次结果保留基线提交号、两端操作系统/架构、安装前缀、数据集、路由、起止时间、命令退出码、refs/objects 对比和实际跳过项。密钥和带凭据的 URL 不写入报告。

### 在 A、B 上核对整棵 xfdoc

先让源目录保持不变。在 A 登记并发布，B 完成 clone 后分别在两个项目根目录运行下列命令。清单写在工作树外，包含空目录、接收端多出的条目、普通文件的执行位和 SHA-256。两端应使用同一 Python 3 环境语义。读取文件使用固定大小缓冲区，兼容 Python 3.8。

```sh
python3 - xfdoc > "${TMPDIR:-/tmp}/xfile-manifest.jsonl" <<'PY'
import hashlib, json, stat, sys, unicodedata
from pathlib import Path

root = Path(sys.argv[1])
if not root.is_dir() or root.is_symlink():
    raise SystemExit("expected a real directory")
rows = []
for path in root.rglob("*"):
    name = unicodedata.normalize("NFC", path.relative_to(root).as_posix())
    mode = path.lstat().st_mode
    if stat.S_ISDIR(mode):
        row = [name, "dir"]
    elif stat.S_ISREG(mode):
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
        row = [name, "file", bool(mode & 0o111), digest.hexdigest()]
    else:
        raise SystemExit("unexpected file type: " + name)
    rows.append(row)
for row in sorted(rows):
    print(json.dumps(row, ensure_ascii=True))
PY
```

将两份清单分别命名为 `A.jsonl` 和 `B.jsonl`，放在同一机器后运行 `diff -u A.jsonl B.jsonl`。退出码 0 表示两端相对路径、类型、普通文件执行标记与内容散列均匹配。用 B 的 `git xfile list --json` 再确认状态为 `ready`，并执行 `git ls-files -- xfdoc`，预期为空。Linux 与 macOS 表示同一名称时可能使用不同的 Unicode 组合形式，清单按 NFC 规范化后比较。

[开发设计与安装说明](dev7-design.md)
