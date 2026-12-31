FROM node:24-alpine
WORKDIR /app
RUN apk add --no-cache su-exec
COPY package.json package-lock.json ./
RUN npm ci --omit=dev --no-audit --no-fund
COPY server.mjs ./
RUN sha256sum server.mjs
COPY docker-entrypoint.sh ./
RUN chmod +x docker-entrypoint.sh
ENV CHAIN_ORDER_FILE=/data/chain-order.json
ENV CHAIN_PROFILES_FILE=/data/chain-profiles.json
ENTRYPOINT ["/app/docker-entrypoint.sh"]
CMD ["node", "server.mjs"]
