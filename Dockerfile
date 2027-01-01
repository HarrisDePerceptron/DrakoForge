# syntax=docker/dockerfile:1

FROM node:22.23.5-trixie-slim AS node-tools

FROM node-tools AS node
WORKDIR /work
COPY package.json package-lock.json ./
RUN --mount=type=cache,target=/root/.npm npm ci --no-audit --no-fund

FROM node AS assets
COPY public ./public
COPY views ./views
RUN cp public/demo.css /tmp/committed-demo.css \
    && npm run build:css \
    && (cmp -s /tmp/committed-demo.css public/demo.css \
        || { echo 'Regenerate public/demo.css with npm run build:css and commit it.' >&2; exit 1; }) \
    && rm public/tailwind.css

FROM gcc:16.2.0-trixie@sha256:b560ecf8f694944afa8137ba7462a73f75bb799880535fcd7e0dfc890ba8b27a AS toolchain
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        autoconf automake clang-format clang-tidy cppcheck cmake libncurses-dev libreadline-dev \
        libtool ninja-build pkg-config \
    && rm -rf /var/lib/apt/lists/*

RUN curl -fsSL -o /tmp/xmake.tar.gz \
        https://github.com/xmake-io/xmake/releases/download/v3.1.2/xmake-v3.1.2.tar.gz \
    && echo '0e068e76c66dddd87573a31b77f37c8c4ebe7d50b0fb48d507dcb902c77e6cc4  /tmp/xmake.tar.gz' \
        | sha256sum --check \
    && mkdir /tmp/xmake \
    && tar -xzf /tmp/xmake.tar.gz --strip-components=1 -C /tmp/xmake \
    && cd /tmp/xmake \
    && ./configure \
    && make -j2 \
    && make install PREFIX=/usr/local \
    && cd / \
    && rm -rf /tmp/xmake /tmp/xmake.tar.gz

# Only the build stages use Xmake as root.
ENV XMAKE_ROOT=y XMAKE_COLORTERM=nocolor
WORKDIR /work

FROM toolchain AS database-toolchain
# The GCC base image ships libpq. Xmake supplies it for PostgreSQL builds.
ARG ENABLE_POSTGRESQL=n
RUN apt-get purge -y libpq-dev libpq5 && ! command -v pg_config

FROM database-toolchain AS development
ENV DRAKOFORGE_DEV_POSTGRESQL=$ENABLE_POSTGRESQL
ARG DEV_UID=1000
ARG DEV_GID=1000
COPY --from=node-tools /usr/local/bin/node /usr/local/bin/node
COPY --from=node-tools /usr/local/lib/node_modules/npm /usr/local/lib/node_modules/npm
COPY scripts/dev.mjs /usr/local/lib/drakoforge/dev.mjs
RUN test "${DEV_UID}" -gt 0 \
    && (getent group "${DEV_GID}" >/dev/null || groupadd -g "${DEV_GID}" dev) \
    && (getent passwd "${DEV_UID}" >/dev/null \
        || useradd -u "${DEV_UID}" -g "${DEV_GID}" -d /dev-home dev) \
    && ln -s ../lib/node_modules/npm/bin/npm-cli.js /usr/local/bin/npm \
    && install -d -o "${DEV_UID}" -g "${DEV_GID}" \
        /dev-home /dev-state /work/build /work/.xmake /work/node_modules /work/public/uploads
ENV HOME=/dev-home XMAKE_ROOT=n
USER ${DEV_UID}:${DEV_GID}
ENTRYPOINT ["node", "/usr/local/lib/drakoforge/dev.mjs"]

FROM database-toolchain AS dependency-base
# Use the same recipe mirror as the Linux dependency lock.
RUN printf '%s\n' 'http1.1' 'retry = 3' 'retry-all-errors' > /root/.curlrc \
    && git config --global url.https://gitlab.com/tboox/xmake-repo.git.insteadOf \
        https://github.com/xmake-io/xmake-repo.git

FROM dependency-base AS dependency-setup
ARG TARGETARCH
ARG XMAKE_VERBOSE=0
COPY xmake.lua xmake-hardening.lua xmake-requires.lock ./
COPY src/framework/xmake/ ./src/framework/xmake/
RUN --mount=type=cache,id=drakoforge-xmake-downloads-${TARGETARCH},target=/root/.xmake/cache/packages,sharing=locked \
    --mount=type=cache,id=drakoforge-xmake-installed-${GCC_VERSION}-${TARGETARCH}-postgresql-${ENABLE_POSTGRESQL},target=/root/.xmake/packages,sharing=locked \
    set --; \
    if [ "$XMAKE_VERBOSE" = 1 ]; then set -- -v; fi; \
    touch /tmp/xmake-config-start \
    && (xmake f "$@" -y -m release --toolchain=gcc --clang_tidy=y --cppcheck=y --warnings_as_errors=y --postgresql="$ENABLE_POSTGRESQL" || { \
        result=$?; \
        find /root/.xmake/cache/packages -type f -path '*/installdir.failed/logs/install.txt' \
            -newer /tmp/xmake-config-start -exec sh -c ' \
                for log do \
                    printf "\nXmake package build log: %s\n" "$log"; \
                    grep -niEm 20 "^FAILED:|error:|killed|no space left" "$log" || true; \
                    tail -n 80 "$log"; \
                done' sh {} +; \
        exit "$result"; \
    }) \
    && mkdir /xmake-installed \
    && cp -a /root/.xmake/packages/. /xmake-installed/

FROM dependency-base AS dependencies
# Mount contents are local to the builder. Restore the package paths for subsequent stages.
COPY --from=dependency-setup /work/ /work/
COPY --from=dependency-setup /root/.xmake/ /root/.xmake/
COPY --from=dependency-setup /xmake-installed/ /root/.xmake/packages/

# Export this target to refresh a platform lock without compiling the app.
FROM scratch AS dependency-lock
COPY --from=dependencies /work/xmake-requires.lock /

FROM dependencies AS build
COPY --from=node /usr/local/bin/node /usr/local/bin/node
COPY --from=node /work/node_modules ./node_modules
COPY package.json package-lock.json .clang-format .clang-tidy .cppcheck-suppressions ./
COPY docs ./docs
COPY scripts/build_docs.mjs ./scripts/build_docs.mjs
COPY src ./src
COPY views ./views
RUN xmake build -j2 app_server \
    && if [ "$ENABLE_POSTGRESQL" = y ]; then \
        xmake install -o /out --bindir=. --headers=n app_server \
        && strip /out/app_server; \
    else \
        install -Dm755 -s build/linux/*/release/app_server /out/app_server; \
    fi \
    && install -Dm644 "$(g++ -print-file-name=libstdc++.so.6)" /out/lib/libstdc++.so.6 \
    && strip --strip-unneeded /out/lib/libstdc++.so.6

FROM build AS test-build
COPY tests ./tests
RUN xmake build -j2 app_tests \
    && xmake build -j2 app_e2e_tests

FROM test-build AS test-sanitizers
RUN xmake f -y -m debug --toolchain=gcc --postgresql=n --sanitizers=y --lto=n \
        --warnings_as_errors=y --clang_tidy=y --cppcheck=y \
    && xmake build -j2 -a \
    && xmake test --output-on-failure

FROM test-build AS test-sqlite
RUN xmake test --output-on-failure

FROM test-sqlite AS postgres-test-runtime
RUN test "$ENABLE_POSTGRESQL" = y
RUN apt-get update \
    && apt-get install -y --no-install-recommends postgresql \
    && rm -rf /var/lib/apt/lists/*

FROM postgres-test-runtime AS test
RUN pg_ctlcluster 17 main start \
    && runuser -u postgres -- createuser --createrole root \
    && runuser -u postgres -- createdb --owner=root drakoforge_test \
    && runuser -u postgres -- createdb --owner=root drakoforge_e2e_test \
    && TEST_POSTGRES_CONNECTION='host=/var/run/postgresql dbname=drakoforge_test user=root' \
       xmake test --output-on-failure app_tests/suite \
    && TEST_POSTGRES_CONNECTION='host=/var/run/postgresql dbname=drakoforge_e2e_test user=root' \
       xmake test --output-on-failure app_e2e_tests/suite \
    && pg_ctlcluster 17 main stop

FROM debian:trixie-slim@sha256:8aa5a7bf5a1955bddbe7d74fcdd0b91ab30e74362a8b73af672b0481b35b44a0 AS runtime
ARG ENABLE_POSTGRESQL=n
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        busybox ca-certificates libbrotli1 libsqlite3-0 libuuid1 zlib1g \
    && if [ "$ENABLE_POSTGRESQL" = y ]; then \
        apt-get install -y --no-install-recommends libgssapi-krb5-2 libldap2; \
    fi \
    && rm -rf /var/lib/apt/lists/* \
    && install -d -o 10001 -g 10001 /opt/app/.local /opt/app/public/uploads \
    && printf '{"server":{"bind_address":"0.0.0.0"}}\n' > /opt/app/config.json

WORKDIR /opt/app
COPY --from=build /out/ ./
COPY --from=assets /work/public/ ./public/
ENV LD_LIBRARY_PATH=/opt/app/lib SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
USER 10001:10001
EXPOSE 8080
HEALTHCHECK --interval=10s --timeout=3s --start-period=10s --retries=3 \
    CMD ["busybox", "wget", "-q", "-T", "2", "-O", "/dev/null", "http://127.0.0.1:8080/status"]
ENTRYPOINT ["/opt/app/app_server"]
