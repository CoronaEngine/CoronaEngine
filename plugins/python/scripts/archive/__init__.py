"""Pure archive parsing utilities.

包标记：消费者都从具体子模块导入（`archive.parser`、`archive.project` 等），这里不 re-export。
本包不 import `host` / `bridge`：它是纯数据层，可脱离原生模块单独测试。
"""
