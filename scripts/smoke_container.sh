#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."
work_dir=$(mktemp -d)
export APP_IMAGE=${APP_IMAGE:-drakoforge:local}
export APP_HOST_PORT=0
APP_JWT_SECRET=$(openssl rand -hex 32)
export APP_JWT_SECRET
unset APP_TEST_USER APP_TEST_PASSWORD
compose=(docker compose --env-file /dev/null -p "cpp-smoke-$RANDOM-$$")

cleanup() {
    local result=$?
    if (( result != 0 )); then
        "${compose[@]}" logs >&2 || true
    fi
    "${compose[@]}" down --volumes || true
    rm -rf "$work_dir"
}
trap cleanup EXIT

"${compose[@]}" run --rm --no-deps --entrypoint /opt/app/drakoforge app schema apply
"${compose[@]}" up --no-build --pull never --wait --wait-timeout 60
"${compose[@]}" logs --no-log-prefix app > "$work_dir/startup"
grep -Eq '^Demo account created\. Username: demo-[[:xdigit:]]{12} Password: [[:xdigit:]]{32}$' \
    "$work_dir/startup"
container=$("${compose[@]}" ps -q app)
docker inspect "$container" | jq -e '.[0].HostConfig.ReadonlyRootfs' >/dev/null
"${compose[@]}" exec -T app sh -ec '
    test "$(id -u)" = 10001
    test "$(id -g)" = 10001
    test -w /opt/app/.local
    test -w /opt/app/public/uploads
    libraries=$(ldd /opt/app/app_server)
    case "$libraries" in
        *"not found"*) printf "%s\n" "$libraries" >&2; exit 1 ;;
    esac
    for tool in gcc g++ clang-format node npm xmake; do
        if command -v "$tool" >/dev/null; then
            echo "Unexpected runtime tool: $tool" >&2
            exit 1
        fi
    done
    test ! -e /opt/app/app_tests
    test ! -e /opt/app/.env
'

base_url="http://$("${compose[@]}" port app 8080)"
http=(curl --fail --silent --show-error --max-time 10)
"${http[@]}" "$base_url/status" | jq -e '.success and .data[0].ok' >/dev/null
"${http[@]}" "$base_url/docs" -o "$work_dir/docs"
grep -q '<title>' "$work_dir/docs"
"${http[@]}" "$base_url/docs/testing" -o "$work_dir/testing-docs"
grep -q '<title>Testing · Drako Forge</title>' "$work_dir/testing-docs"
"${http[@]}" "$base_url/social/login" -o "$work_dir/login"
grep -q '/public/demo.css' "$work_dir/login"
for asset in demo.css theme.js social.js todos.js; do
    "${http[@]}" "$base_url/public/$asset" -o "$work_dir/$asset"
    cmp "public/$asset" "$work_dir/$asset"
done

credentials='{"username":"container-smoke","password":"container-smoke-password"}'
"${http[@]}" --json "$credentials" "$base_url/api/signup" >/dev/null
"${http[@]}" --json "$credentials" --cookie-jar "$work_dir/session" \
    "$base_url/api/login" | jq -e '.success' >/dev/null
printf '%%PDF-1.4\nContainer smoke test\n' > "$work_dir/sample.pdf"
upload_path=$("${http[@]}" --cookie "$work_dir/session" \
    --form "file=@$work_dir/sample.pdf" "$base_url/api/uploads" \
    | jq -er '.data[0].url | select(startswith("/public/uploads/"))')

"${compose[@]}" up --no-build --pull never --force-recreate --wait --wait-timeout 60
base_url="http://$("${compose[@]}" port app 8080)"
"${http[@]}" --cookie "$work_dir/session" "$base_url/api/me" \
    | jq -e '.data[0].username == "container-smoke"' >/dev/null
"${http[@]}" --json "$credentials" "$base_url/api/login" >/dev/null
"${http[@]}" "$base_url$upload_path" -o "$work_dir/download.pdf"
cmp "$work_dir/sample.pdf" "$work_dir/download.pdf"
