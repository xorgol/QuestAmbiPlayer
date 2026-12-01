#!/usr/bin/env bash
# Fetch third-party C++ dependencies required to build QuestAmbiPlayer from source.
#
# Usage: ./setup_deps.sh
set -euo pipefail

# ==============================================================================
# Constants
# ==============================================================================

readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly THIRD_PARTY_DIR="${SCRIPT_DIR}/third_party"

readonly RESONANCE_URL="https://github.com/resonance-audio/resonance-audio.git"
readonly RESONANCE_REF="master"
readonly RESONANCE_DIR="${THIRD_PARTY_DIR}/resonance-audio"

# Eigen MUST be pinned to 3.4.0; master breaks Resonance Audio compilation
readonly EIGEN_URL="https://gitlab.com/libeigen/eigen.git"
readonly EIGEN_REF="3.4.0"
readonly EIGEN_DIR="${RESONANCE_DIR}/third_party/eigen"

readonly PFFFT_URL="https://bitbucket.org/jpommier/pffft.git"
readonly PFFFT_REF="master"
readonly PFFFT_DIR="${RESONANCE_DIR}/third_party/pffft"

# ==============================================================================
# Helpers
# ==============================================================================

# Clone a repository at a specific branch or tag if destination is missing
clone_if_missing() {
  local repo_url="$1"
  local repo_ref="$2"
  local dest_dir="$3"

  if [[ -d "$dest_dir" ]]; then
    echo "Already present: $dest_dir"
    return 0
  fi

  mkdir -p "$(dirname "$dest_dir")"
  echo "Cloning $repo_url ($repo_ref) -> $dest_dir"
  git clone --depth 1 --branch "$repo_ref" "$repo_url" "$dest_dir"
}

# ==============================================================================
# Main
# ==============================================================================

# Ensure git is available before attempting any network clones
if ! command -v git >/dev/null 2>&1; then
  echo "Error: 'git' is required to fetch C++ dependencies but was not found." >&2
  exit 1
fi

clone_if_missing "$RESONANCE_URL" "$RESONANCE_REF" "$RESONANCE_DIR"
clone_if_missing "$EIGEN_URL" "$EIGEN_REF" "$EIGEN_DIR"
clone_if_missing "$PFFFT_URL" "$PFFFT_REF" "$PFFFT_DIR"

echo ""
echo "All third-party dependencies are ready under: $THIRD_PARTY_DIR"
