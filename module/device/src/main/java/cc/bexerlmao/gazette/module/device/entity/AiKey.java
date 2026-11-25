package cc.bexerlmao.gazette.module.device.entity;

import com.baomidou.mybatisplus.annotation.IdType;
import com.baomidou.mybatisplus.annotation.TableId;
import com.baomidou.mybatisplus.annotation.TableName;
import lombok.Data;

import java.time.LocalDateTime;

/**
 * AI Key/凭据（GLM / DeepSeek），见 t_ai_key —— 每个 Key/凭据分开一行存储。
 * 敏感字段 AES 加密存储。停用（enabled=false）后不参与用量拉取与 AI 代理。
 */
@Data
@TableName("t_ai_key")
public class AiKey {

    @TableId(type = IdType.AUTO)
    private Long id;

    /** 所属平台：glm / deepseek */
    private String provider;

    /** 备注名（如"主账号"；平台各 Key 用量饼图的标签） */
    private String label;

    /** API Key（AES 加密存储） */
    private String apiKey;

    /** 认证方式：api_key / platform_cookie / platform_password */
    private String authType;

    /** 平台登录账号（手机号/邮箱，明文；不涉密） */
    private String account;

    /** 平台登录密码（AES 加密存储） */
    private String secretEnc;

    /** 平台登录态 Cookie（AES 加密存储） */
    private String cookieEnc;

    /** 停用后不参与用量拉取与 AI 代理 */
    private Boolean enabled;

    private LocalDateTime createdAt;

    private LocalDateTime updatedAt;
}
