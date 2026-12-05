# XFile 路径的 Unicode 数据

XFile 把路径按 UTF-8 解码，在 Linux 与 macOS 上使用同一份 Unicode Character Database 15.1.0 规则。每个组件先做规范分解 NFD，再做完整默认大小写折叠与 NFD。碰撞键还忽略 Unicode 默认可忽略字符，以覆盖常见文件系统别名。文件名显示及线上的名称保留原始 UTF-8。工作树内容指纹只对路径做保留大小写的 NFD，因此在文件系统自动分解名称时仍能校验内容。每个目录下具有相同碰撞键的不同名称会被拒绝。例如，同一目录内的 Straße 与 STRASSE，或由不同编码序列表示的 Café，均会冲突。部分包含不同表情选择器或零宽字符的名字同样会冲突。

内核拒绝非正规 UTF-8、路径分隔符、保留设备名称及 Git 元数据别名。较早版本已经登记的保留名字仍支持查看与删除。磁盘比较允许系统把同一 inode 的单一拼写做规范分解，遇到两个不同的目录项会报告冲突。对少数文件系统或平台有额外保留名称时，系统返回的创建/打开失败按操作错误处理。

## 表源与维护

从 Unicode 官方 [UCD 15.1.0](https://www.unicode.org/Public/15.1.0/ucd/) 目录取得 UnicodeData.txt、CaseFolding.txt、DerivedCoreProperties.txt。generate.py 固定校验三份输入的 SHA-256，生成 xfile/xfunicode-data.h。Hangul 的标准分解使用算法。表内包含修改、裁剪后的代码点属性，版权和使用条款见本目录 LICENSE.txt。普通 Git 构建直接编译提交的只读数据和 C 实现。Python 仅在重新生成数据和运行维护者测试时使用。

从项目根目录可运行以下命令。首次参数是本地解压的 UCD 目录，第二个参数是输出文件。升级表版本时请同时更新源文件摘要，重跑规范化与大小写折叠一致性测试，并检查持久化路径与目录指纹兼容性。

    python3 contrib/xfile/unicode/generate.py /usr/share/unicode /tmp/xfunicode-data.h
    cmp /tmp/xfunicode-data.h xfile/xfunicode-data.h

contrib/xfile/tests/unicode_paths.py 可以读取官方 NormalizationTest.txt 与 CaseFolding.txt 运行独立测试。现有 dev.1 加密样本位于 contrib/xfile/tests/dev1-vault.json，使用公开合成测试密钥。
