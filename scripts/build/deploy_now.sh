#!/bin/bash
# 保留旧入口，统一由 deploy.sh 同步 Agent 和全部依赖头。
exec bash "$(dirname "$0")/deploy.sh" agent "$@"
