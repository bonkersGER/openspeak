# The server with its web interface. See compose.yaml for how to run it.
#
# The checksums make every build start from the same images. .github/dependabot.yml renews them.
FROM node:26-trixie-slim@sha256:a74d637856659a6f5bb7e8e815a0c9c0be1901711ae0d0279c1e8a53e8d0c27e AS web
WORKDIR /src/web
COPY web/package.json web/package-lock.json ./
RUN npm ci --ignore-scripts --no-audit --no-fund
COPY web ./
RUN npm run build

FROM rust:1.100-slim-trixie@sha256:ad7ede69a91f2774ba938f9beeb7971568f056854f269b7be7b27cfb4d72062e AS server
WORKDIR /src
COPY server server
COPY --from=web /src/web/dist web/dist
RUN cd server && cargo build --release --locked --package openspeak-server
# Where the database file goes, owned by the user that runs the server.
RUN mkdir /data

# No shell and no package manager; runs as an ordinary user.
FROM gcr.io/distroless/cc-debian13:nonroot@sha256:147226966a55b5d45e282d5c504872f2b0abcc2ef2a3a7eba44f8e175f872bdd
LABEL org.opencontainers.image.title="OpenSpeak server" \
      org.opencontainers.image.licenses="AGPL-3.0-only"
COPY --from=server /src/server/target/release/openspeak-server /usr/local/bin/
COPY --from=server --chown=nonroot:nonroot /data /data
WORKDIR /data
VOLUME /data
ENV OPENSPEAK_LISTEN=0.0.0.0:9870 \
    OPENSPEAK_DATABASE_URL=sqlite:///data/openspeak.db
EXPOSE 9870/tcp 9870/udp 9871/udp 9872/udp 9880-9979/udp
ENTRYPOINT ["openspeak-server"]
