#!/bin/bash
# Makes out/KoboRoot.tgz from out/glide.  The Kobo unpacks it over / when it finds it in .kobo.
set -e
cd "$(dirname "$0")"; R=$(mktemp -d); trap 'rm -rf "$R"' EXIT; A=$R/mnt/onboard/.adds
echo "322ff9aa863860e8f5f7e0b55cae561c54bf95983b9bce1d19819d1225d064af  package/NickelMenu-0.6.0.tgz" | sha256sum -c --quiet
tar xzf package/NickelMenu-0.6.0.tgz -C "$R"
mkdir -p "$A/glide/fonts" "$A/nm"
cp out/glide package/start.sh LICENSE "$A/glide/"; cp README.md "$A/glide/README.txt"; cp fonts/*.?tf "$A/glide/fonts/"; cp -r licenses "$A/glide/"
cp package/menu "$A/nm/glide"
tar czf "$A/glide/source.tar.gz" --exclude=NickelMenu-0.6.0.tgz --exclude='*.?tf' --owner=0 --group=0 build.sh package.sh README.md LICENSE src tools tests patches package
chmod -R u=rwX,go=rX "$R"; chmod 755 "$A/glide/glide" "$A/glide/start.sh"
# old tar format: the Kobo's busybox does not know newer ones.  Files only, so that no existing folder's rights are changed.
(cd "$R" && find . -type f | sort | tar czf - --format=ustar --owner=0 --group=0 --no-recursion -T -) >out/KoboRoot.tgz
ls -la out/KoboRoot.tgz
