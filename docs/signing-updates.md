# Signing updates

The client looks for updates in the releases on GitHub and checks every download against the
checksum that GitHub gives for it. That shows that the file arrived as it was published, but not who
published it: whoever can change a release also changes the checksum. A signature with a key of our
own closes that gap. It is separate from a certificate for Windows, costs nothing, and does not
change the warning about an unknown publisher.

**As long as no key is built into the client, nothing is checked beyond the checksum.** Once there
is one, the client refuses every update without a valid signature.

## How it works

Next to `OpenSpeak-Setup-1.2.3.exe`, the release has `OpenSpeak-Setup-1.2.3.exe.sig` with an Ed25519
signature in Base64. It covers this text, without a line break at the end:

```
openspeak update v1
1.2.3
<SHA-256 of the installer, in lower case hex>
```

The version is part of it, so an old installer cannot be offered as a new one. The client checks the
signature before it downloads the installer, and the checksum before it starts it. Older clients
ignore the additional file.

## Making a key

With OpenSSL 3, for example in Git Bash on Windows:

```sh
openssl genpkey -algorithm ed25519 -aes-256-cbc -out openspeak-update.pem
openssl pkey -in openspeak-update.pem -pubout -outform DER | tail -c 32 | openssl base64
```

The first line asks for a password and writes the private key. Keep it outside of the repository,
with a copy in a safe place. The second line prints the public key, 44 characters long. It goes into
`Updates::defaultKeys()` in `client/app/updates.cpp`:

```cpp
return {"<the 44 characters>"};
```

It is a good idea to make a second key right away, add its public part as well, and lock its private
part away. If the first one is lost or stolen, a version signed with the second can bring new keys.
**If all private keys are lost, clients no longer update themselves,** and everybody has to download
the next version by hand.

## Signing

Every release after the first one with a key needs a signature. There are two ways:

**By hand.** The private key never reaches GitHub. Set the variable `OPENSPEAK_SIGN_BY_HAND` of the
repository to `true` (Settings, Secrets and variables, Actions, Variables). Releases then start as a
draft, which clients do not see. Then, where the key is:

```sh
gh release download v1.2.3 --pattern "OpenSpeak-Setup-*.exe"
scripts/sign-update.sh openspeak-update.pem OpenSpeak-Setup-1.2.3.exe
gh release upload v1.2.3 OpenSpeak-Setup-1.2.3.exe.sig
gh release edit v1.2.3 --draft=false
```

The script asks for the password of the key twice, and prints the public key at the end.

**In GitHub Actions.** Put the private key into the secret `OPENSPEAK_UPDATE_KEY`, without a password:
`openssl pkey -in openspeak-update.pem` prints it like that. The workflow then signs every release
by itself.

## What it protects against

| Somebody can | Key in a GitHub secret | Key only with the maintainer |
|---|---|---|
| replace files of a release or publish one of their own | refused by the client | refused by the client |
| change the workflow or push a tag, as with a stolen account | **not protected**: they can have their installer signed, or read the key | refused, as long as nobody signs it by hand |
| put something bad into the code or a library before it is built | not protected | not protected, unless it is noticed before signing |

An environment with a required reviewer for the job `release` makes the second row harder with a
secret, too, if the secret belongs to that environment. The client cannot protect people who
download an installer in the browser and start it themselves.
