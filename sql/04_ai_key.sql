-- =====================================================================
-- AI Key/凭据表（见 docs/dynamic-content-design.md §4.1）
--
-- 设计原则：每个平台的每个 Key/凭据【分开一行】存储（旧 t_data_source
--   是"一平台一行"，GLM 与 DeepSeek 的配置挤在同一张表里）。
--
--   - provider   所属平台：glm / deepseek
--   - label      备注名（如"主账号"、"测试 Key"），饼图标签也用它
--   - api_key    平台 API Key（AES 加密，密钥 gazette.security.secret）
--   - auth_type  认证方式：api_key / platform_cookie / platform_password
--   - account/secret_enc 平台账号密码（⚠️ AES 加密存储，UI 明确警告后用户自担）
--   - cookie_enc 平台登录态 Cookie（AES 加密，失效后重新粘贴）
--   - enabled    停用后不参与用量拉取与 AI 代理
--
-- 用量等业务数据一律【不落库】：服务端渲染时实时向各平台拉取
-- （GLM 账单接口 / DeepSeek 余额与平台用量接口），仅 60s 内存缓存防频控。
-- =====================================================================
CREATE TABLE IF NOT EXISTS t_ai_key
(
    id         BIGSERIAL PRIMARY KEY,
    provider   VARCHAR(32) NOT NULL,      -- 所属平台：glm / deepseek
    label      VARCHAR(64),               -- 备注名（饼图各 Key 标签）
    api_key    VARCHAR(512),              -- API Key（AES 加密存储）
    auth_type  VARCHAR(32) NOT NULL DEFAULT 'api_key',
    account    VARCHAR(128),              -- 平台登录账号（手机号/邮箱，明文）
    secret_enc VARCHAR(512),              -- 平台登录密码（AES 加密存储）
    cookie_enc TEXT,                      -- 平台登录态 Cookie（AES 加密存储）
    enabled    BOOLEAN NOT NULL DEFAULT TRUE,
    created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE INDEX IF NOT EXISTS idx_ai_key_provider ON t_ai_key (provider);

COMMENT ON TABLE  t_ai_key           IS 'AI Key/凭据表（每 Key 一行；用量数据实时拉取，不落库）';
COMMENT ON COLUMN t_ai_key.provider   IS '所属平台：glm / deepseek';
COMMENT ON COLUMN t_ai_key.label      IS '备注名（如"主账号"；平台各 Key 用量饼图的标签）';
COMMENT ON COLUMN t_ai_key.api_key    IS 'API Key（AES 加密存储）';
COMMENT ON COLUMN t_ai_key.auth_type  IS '认证方式：api_key / platform_cookie / platform_password';
COMMENT ON COLUMN t_ai_key.account    IS '平台登录账号（手机号/邮箱，明文）';
COMMENT ON COLUMN t_ai_key.secret_enc IS '平台登录密码（AES 加密）';
COMMENT ON COLUMN t_ai_key.cookie_enc IS '平台登录态 Cookie（AES 加密，失效后重新粘贴）';
COMMENT ON COLUMN t_ai_key.enabled    IS '停用后不参与用量拉取与 AI 代理';

-- ---------------------------------------------------------------------
-- 旧表迁移：t_data_source（一平台一行）→ t_ai_key（仅当新表为空时执行一次）
-- 迁移完成后 t_data_source 不再被代码读写，确认无误后可手动 DROP。
-- ---------------------------------------------------------------------
INSERT INTO t_ai_key (provider, label, api_key, auth_type, account, secret_enc, cookie_enc, enabled)
SELECT provider, provider, api_key, auth_type, account, secret_enc, cookie_enc, TRUE
FROM t_data_source
WHERE NOT EXISTS (SELECT 1 FROM t_ai_key);

-- 确认迁移无误后手动执行：
-- DROP TABLE IF EXISTS t_data_source;
