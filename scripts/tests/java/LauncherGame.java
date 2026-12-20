import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/*
 * A stand-in for Minecraft, for t_portablemc: PortableMC downloads it
 * from the test's server as the game's client.jar, LauncherGreeting as
 * one of its libraries, and starts it the way it starts the game, with
 * the arguments the version's description lists. It says what it was
 * given, and reads what the launcher downloaded for it as the game
 * reads its sounds: through the asset index.
 */
public class LauncherGame {
    public static void main(String[] args) throws Exception {
        Map<String, String> a = new HashMap<>();
        for (int i = 0; i + 1 < args.length; i += 2)
            a.put(args[i], args[i + 1]);

        System.out.println("game: player " + a.get("--username") + " "
                           + a.get("--uuid"));
        System.out.println("game: access token " + a.get("--accessToken"));
        System.out.println("game: xuid " + a.get("--xuid") + ", version "
                           + a.get("--version") + " ("
                           + a.get("--versionType") + ")");
        System.out.println("game: launcher "
                           + System.getProperty("minecraft.launcher.brand")
                           + " "
                           + System.getProperty("minecraft.launcher.version"));
        System.out.println("game: on Java " + Runtime.version().feature()
                           + ", heap up to "
                           + Runtime.getRuntime().maxMemory() / (1 << 20)
                           + " MiB");
        System.out.println("game: the library says " + LauncherGreeting.text());

        Path assets = Path.of(a.get("--assetsDir"));
        String index = Files.readString(assets.resolve("indexes")
                                        .resolve(a.get("--assetIndex") + ".json"));
        Matcher m = Pattern.compile("\"threados/hello\\.txt\"\\s*:\\s*\\{[^}]*"
                                    + "\"hash\"\\s*:\\s*\"([0-9a-f]{40})\"")
                           .matcher(index);
        String asset = "(not in the index)";
        if (m.find()) {
            String hash = m.group(1);
            asset = Files.readString(assets.resolve("objects")
                                     .resolve(hash.substring(0, 2))
                                     .resolve(hash)).trim();
        }
        System.out.println("game: the asset threados/hello.txt says " + asset);

        String log = System.getProperty("log4j.configurationFile");
        System.out.println("game: log configuration "
                           + (log == null ? "none"
                              : Files.size(Path.of(log)) + " bytes"));
        System.out.println("game: done");
    }
}

class LauncherGreeting {
    static String text() {
        return "hello from a library";
    }
}
