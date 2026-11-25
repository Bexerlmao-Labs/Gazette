-- =====================================================================
-- gazette-press 初始化脚本
-- 用法：psql -U <user> -d <database> -f sql/init.sql
-- 说明：使用 \ir 按相对路径引入各建表脚本
-- 执行顺序：画面场景 -> 设备（外键依赖：device->scene）
--          -> AI 用量（凭证表 + 按平台/Key 分行存储）
-- =====================================================================
\set ON_ERROR_STOP on

\ir 01_scene.sql
\ir 02_device.sql
\ir 03_token_usage.sql
\ir 04_ai_key.sql
