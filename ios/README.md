# Fortnite 3.6 (CL-4016789) – Soporte iOS para Fortnite-Offline-Server

Permite conectar un cliente iOS de **Fortnite 3.6 (CL-4016789)** directamente al servidor local en tu PC (`Core-Backend :5595`, XMPP `:5222` y partidas con bots `CoreV2 :7777`) **sin pasar por Epic Games**.

## Qué incluye
- **`fnredir/fnredir.c` + `fnredir.dylib` (`arm64-apple-ios11.0`):** equivalente al plugin `fnredir.prx` de PS4.
  - Intercepta `NSURLRequest`, `NSMutableURLRequest`, `NSURLSession` (`__NSURLSessionLocal`), `SFSafariViewController`, `SFAuthenticationSession` y `getaddrinfo` (XMPP).
  - Redirige todo el tráfico de `.epicgames.com`, `.epicgames.net`, `.fortnite.com` y `.unrealengine.com` hacia `http://<IP_PC>:5595`.
  - Lee su configuración de `Documentos/fnredir.ini` (visible en la app **Archivos** de iOS) y guarda un log de conexiones en `Documentos/fnredir.log`.
- **`build-ipa.py`:** combina el `.ipa` base descifrado de 3.6 + los archivos de `3.6-CL-4016789-IOS.zip`:
  - Inserta `LC_LOAD_DYLIB` (`@executable_path/Frameworks/fnredir.dylib`) en `FortniteClient`.
  - Mete `fortnitegame_sf_metal.metallib` y `pakchunk0..2-iosclient.{pak,sig}` en `cookeddata/fortnitegame/content/` (minúsculas) y elimina `cloudcontent.json` para evitar descargas de Epic.
  - Activa en `Info.plist`: `NSAllowsArbitraryLoads`, `NSLocalNetworkUsageDescription`, y `UIFileSharingEnabled` (app Archivos).

## Cómo instalar en el iPhone (sin jailbreak)
1. Firma e instala `ios/Fortnite-3.6-Offline-iOS.ipa` en tu iPhone usando **Sideloadly**, **AltStore**, **SideStore**, **Feather** o **Xcode**.
2. Arranca el servidor en tu PC:
   ```powershell
   cd server
   node start.mjs
   ```
   *(Asegúrate de que tu iPhone y tu PC están en el mismo Wi-Fi y que el Firewall de Windows permite `node.exe` en red privada).*
3. Abre **Fortnite 3.6** en el iPhone y acepta el permiso de **Red local** si iOS lo pide.
4. En el inicio de sesión elige iniciar con cuenta existente y entra con **tu cuenta local** (nunca uses tu cuenta real de Epic Games):
   - **`iPhone@core.com`** o **`Everything@core.com`** (con cualquier contraseña) → todo desbloqueado y Pase de Batalla al nivel 100.
   - **`tunombre@core.com`** (con cualquier contraseña) → cuenta nueva con progresión normal.
   - También puedes crear/gestionar cuentas con contraseña desde el navegador en `http://<IP_PC>:5595/portal`.

## Si cambia la IP de tu PC
No hace falta volver a firmar el `.ipa`:
1. Abre la app **Archivos** en el iPhone → **En mi iPhone** → **Fortnite 3.6**.
2. Edita `fnredir.ini` y cambia `target=http://<NUEVA_IP>:5595`.
3. Revisa `fnredir.log` en la misma carpeta si quieres ver qué dominios se han redirigido.

## Recompilar `fnredir.dylib` o reempaquetar el `.ipa`
```powershell
powershell -ExecutionPolicy Bypass -File ios/fnredir/build.ps1 -DefaultTarget "http://192.168.1.222:5595"
python ios/build-ipa.py `
  --ipa "C:\Users\jj\Downloads\Fortnite Release-3.6-CL-4016789.ipa" `
  --build-zip "C:\Users\jj\Downloads\3.6-CL-4016789-IOS.zip" `
  --target "http://192.168.1.222:5595" `
  --out "ios\Fortnite-3.6-Offline-iOS.ipa"
```
