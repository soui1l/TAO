# Signing tone deaf

Windows shows "Windows protected your PC / unknown publisher" for any downloaded exe without a trusted signature, and
antivirus engines guess more harshly about unsigned files. No code change removes that; a signature does. A self-signed
certificate doesn't help: Windows treats it like no signature.

`build.ps1` signs the hook DLL, `tone-deaf.exe` and `tone-deaf-setup.exe`, in that order, as soon as
`tools\sign.local.ps1` exists. It stops if a signature isn't valid and timestamped.

## Azure Artifact Signing (about $10 a month; individuals: USA and Canada only)

**The certificate is public.** Everyone who downloads tone deaf can read the signer's legal first and last name, city,
state and country in it (not the street or email).

1. **Azure:** get a pay-as-you-go subscription (free, trial and sponsored ones are refused). Its billing account must be of
   the type **Individual**, with the legal name and address exactly as on a government ID. Set this right before step 3.
2. In the [portal](https://portal.azure.com): Subscriptions > yours > Resource providers > **Microsoft.CodeSigning** > Register.
3. Artifact Signing Accounts > **Create**, pricing tier **Basic**. A full month is billed from here, however late it starts.
4. In that account: Access control (IAM) > Add role assignment, twice, both to yourself: **Artifact Signing Identity
   Verifier** and **Artifact Signing Certificate Profile Signer**.
5. Identity validations > change Organization to **Individual** > New identity > **Public**. When it says "Action
   required", open the link and follow the ID check (a photo ID, a phone and the Microsoft Authenticator app).
6. When it says "Completed": Certificate profiles > Create > **Public Trust**. Leave street address and postal code unticked.

Then, on the PC that builds:

1. Install the tools: `winget install -e --id Microsoft.Azure.ArtifactSigningClientTools`
2. Save the account's details as `tools\sign.local.json` (the endpoint must match the account's region):

   ```json
   { "Endpoint": "https://cus.codesigning.azure.net", "CodeSigningAccountName": "...", "CertificateProfileName": "..." }
   ```
3. Save this as `tools\sign.local.ps1`, with the two paths where the tools were installed:

   ```powershell
   param($File)
   & "<path>\x64\signtool.exe" sign /fd SHA256 /tr http://timestamp.acs.microsoft.com /td SHA256 `
       /dlib "<path>\x64\Azure.CodeSigning.Dlib.dll" /dmdf "$PSScriptRoot\sign.local.json" $File
   ```

Both files are git-ignored. Any other certificate works too: only the command in `sign.local.ps1` differs.

## Without your own name on it

A certificate always carries the verified legal name of whoever it was issued to. Two routes put another name there:

- **Microsoft Store (MSIX package):** free, no SmartScreen warnings, Microsoft signs. Customers see a publisher name you
  choose; Microsoft checks an ID and a selfie. A packaged app may not load a DLL into other programs, so the game capture hook
  (`src/game.cpp`) would have to go (window and screen capture stay). Settings, cache and logs would move out of the
  program folder, and updates and "start with Windows" would go through Windows.
- **[SignPath Foundation](https://signpath.org/terms):** free, the publisher is SignPath Foundation. Needs an open source
  license, builds made in CI, and a project that already has a verifiable reputation.

## What to expect

- The publisher's verified name shows at once. SmartScreen can still warn on the first releases, until enough people have
  installed them; that trust then carries over to later releases **signed with the same identity**.
- If an antivirus still flags a release, report it as a false positive, with that exact file:
  Microsoft <https://www.microsoft.com/en-us/wdsi/filesubmission> (choose "Software developer"); others have their own form.

Sources: Microsoft's [code signing options](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/code-signing-options),
[packaging limits](https://learn.microsoft.com/en-us/windows/msix/desktop/desktop-to-uwp-prepare),
[Artifact Signing quickstart](https://learn.microsoft.com/en-us/azure/artifact-signing/quickstart) and [FAQ](https://learn.microsoft.com/en-us/azure/artifact-signing/faq).
