# gazette-press 后端镜像
# 构建上下文已包含 CI 在 workspace 编译好的 fat jar（target/application-*.jar）
FROM docker.m.daocloud.io/library/eclipse-temurin:17-jre

LABEL authors="xuluh"

WORKDIR /app

COPY target/application-*.jar app.jar

ENV TZ=Asia/Shanghai \
    JAVA_OPTS=""

EXPOSE 8080

ENTRYPOINT ["sh", "-c", "java $JAVA_OPTS -jar app.jar"]
