#!/bin/sh
# One-time: makes your signing key and prints what to add as GitHub repo secrets
# (Settings > Secrets and variables > Actions > New repository secret).
# KEEP usm-release.jks and its passwords safe and backed up: losing them means future updates cannot install over old ones.
set -e
PASS="${1:?usage: make_keystore.sh <a-password-you-choose>}"
keytool -genkeypair -v -keystore usm-release.jks -alias SuzuyaAkari -keyalg RSA -keysize 2048 -validity 36500 \
  -storepass "$PASS" -keypass "$PASS" -dname "CN=SuzuyaAkari"
echo
echo "Add these four secrets:"
echo "  USM_KEYSTORE_PASSWORD = $PASS"
echo "  USM_KEY_PASSWORD      = $PASS"
echo "  USM_KEY_ALIAS         = SuzuyaAkari"
echo "  USM_KEYSTORE_BASE64   = (the single line below)"
base64 -w0 usm-release.jks 2>/dev/null || base64 usm-release.jks | tr -d '\n'
echo
