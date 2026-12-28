# Suivre la mémoire privée de l’hôte

Le bilan habituel reste à cinq minutes. Le mode détaillé est local et facultatif. Il ne déclenche aucune collecte, purge, libération ou réduction du jeu de travail supplémentaire. Il ne lit aucun contenu de compte. Garder les journaux bruts hors Git.

## Activer le relevé

Utiliser un hôte recompilé avec cette fonctionnalité. Pour l’hôte autonome, suivre les [instructions de compilation et de déploiement](../README.md#4-validation-du-profil-local-et-génération-de-la-dll-autonome). Les commandes suivantes partent de la racine du projet `single-window`. Pour une copie de travail distincte, affecter à `$client` le répertoire contenant la DLL effectivement chargée.

```powershell
$client = python -B -c "import sys; sys.path[:0]=['Tools','Tools/Profiles']; from profile_validator import resolve_installed_client_root; print(resolve_installed_client_root())"
$flag = Join-Path $client 'single-window-memory.flag'
New-Item -ItemType File -Path $flag
```

Le fichier est détecté au démarrage de l’hôte. On peut aussi définir `$env:SINGLE_WINDOW_MEMORY_PROFILE = '1'` dans le terminal qui lance le processus parent. Un lanceur déjà ouvert peut ignorer cette variable. L’une ou l’autre méthode suffit. Vérifier la présence de `memory_profile=enabled` dans le journal habituel et de lignes `memory_sample` dans le fichier dédié.

Une fois la capture commencée, retirer le marqueur créé pour cet essai ou la variable choisie pour retrouver le comportement habituel au prochain démarrage.

```powershell
Remove-Item -LiteralPath $flag
# Si la variable a été choisie
Remove-Item Env:SINGLE_WINDOW_MEMORY_PROFILE -ErrorAction SilentlyContinue
```

## Analyser

```powershell
$log = Join-Path $client 'shared-engine-logs/single-window-memory.log'
python -B -X utf8 Tools/Trial/analyze_memory_profile.py $log --since-s 600
```

Si le dossier client est inaccessible en écriture, chercher dans `$env:TEMP\shared-engine-logs`. Le journal tourne à 4 Mio et conserve un seul fichier précédent en `.old`. L’outil lit automatiquement les deux et garde la dernière exécution. Il accepte aussi les anciens journaux `single-window-host.log` et leurs exports CSV comportant `uptime_s`, `accounts` et `private_mb`. Les anciens relevés ne fournissent pas toujours les phases, les minima ou le détail par propriétaire.

1. Garder deux comptes sur une carte connue, à résolution et visibilité constantes. Laisser passer l’échauffement. Ajuster `--since-s` à la durée réellement observée.
2. Comparer un repos prolongé et un parcours répété sur les mêmes cartes. Les mesures se font pendant les trames de présentation. Une pause du moteur peut espacer les points.
3. Garder un compte ouvert, fermer le second puis attendre au moins 45 s après le déchargement et la fin des chargements. Rouvrir le second et répéter sur 20 cycles. Une fermeture interrompue, une opération encore en cours ou la fin de l’hôte peuvent empêcher l’observation du retour au repos.
4. L’outil regroupe les points par nombre de comptes et état de fenêtre. Il écarte les phases de démarrage, fermeture, chargement, les hausses brusques signalées et les 30 premières secondes après changement de phase ou intervention mémoire. Ces filtres ne garantissent pas une charge identique. Pour chaque compteur ayant au moins dix points valides, comparer les médianes des cinq premiers et cinq derniers et la pente linéaire en unités par heure.
5. Le bilan de fermeture retient un seul point admissible après chaque demande de déchargement de fermeture acceptée. Une hausse de plus de 5 % entre les deux groupes de cinq retours déclenche une alerte. Contrôler que la charge est comparable avant de conclure.

## Lire les signaux

Le privé engagé et le tas utilisé sont échantillonnés environ chaque seconde. Le relevé complet intervient toutes les 15 s, lors des changements de phase observés et des actions de maintenance. Un saut de privé d’au moins 64 Mio entre deux mesures avance le relevé si le précédent date d’au moins 5 s. Le coût `probe_us` inclut le parcours des registres sur le thread principal, hors écriture du fichier. Garder ce mode désactivé pour mesurer les temps de trame de référence.

| Signal | Interprétation |
|---|---|
| `private_mb`, `private_min_mb`, `private_max_mb`, `peak_commit_mb` | [Engagement privé Windows](https://learn.microsoft.com/en-us/windows/win32/api/psapi/ns-psapi-process_memory_counters_ex2) courant, extrêmes échantillonnés depuis le dernier relevé et pic sur la vie du processus. Les fenêtres de mesure redémarrent aux changements de phase et aux interventions. |
| `private_ws_mb`, `rss_mb`, `handles` | Résident privé si disponible, résident total et nombre de handles Windows. Une baisse du résident après `trim` ne démontre aucune restitution du privé engagé. |
| `gc_heap_mb`, `gc_used_mb`, `gc_min_mb`, `gc_samples` | Taille du tas managé, occupation instantanée, minimum observé et nombre de points valides. Ce minimum peut tomber entre deux collectes. |
| `unity_used_mb`, `unity_res_mb`, `gfx_mb`, `tex_mb`, `mesh_mb`, `audio_mb` | Compteurs exposés par Unity. Les périmètres se recouvrent avec le tas et les mesures Windows. Ne pas les additionner. Un champ absent ou négatif indique une mesure indisponible. |
| `slotN` | Génération locale du compositeur, UniTask, inscriptions de délégués, tweens, handles de références statiques isolées, appels de transition. Le zéro désigne le compositeur principal. Le rapport sépare les générations réouvertes. Les transitions comptent les appels observés et peuvent inclure plusieurs appels par carte. |
| `*_current`, `*_retired`, `*_expired` | Cibles encore résolues dans leur génération, cibles résolues après fermeture et cibles disparues en attente de purge. Une cible encore résolue peut être conservée ailleurs. Vérifier `weak_tracking` avant toute attribution au registre. |
| `delegate_capacity`, `hidden_handles`, `anim_deferred`, `skins_pending`, `entities_pending`, `sprites_live`, `fmod_*` | Capacité en entrées, références de vue, files et ressources suivies. `sprites_live` provient du dernier balayage. Ces nombres ne mesurent pas la taille des objets référencés. |
| `action`, `applied`, `stable_s` | Action demandée, résultat de l’adaptateur et temps depuis la dernière intervention ou transition observée. La confirmation de fin relance la mesure de stabilité. |
| `unloads`, `unloading`, `unloads_completed` | Déchargements suivis, opération en cours et fins confirmées par [AsyncOperation.isDone](https://docs.unity3d.com/6000.3/Documentation/ScriptReference/AsyncOperation-isDone.html). Les anciens journaux indiquent uniquement le nombre d’appels. |

Un tas utilisé qui redescend alors que le privé reste élevé justifie de rejouer le même parcours pour observer la réutilisation des réserves. Si les minima et les références d’une génération retirée continuent de croître ensemble, examiner d’abord le propriétaire concerné. Le journal ne donne ni pile d’allocation native, ni graphe de références, ni ventilation exacte des octets par compte.

## Quand les cartes restent noires

Le catalogue local doit inclure les champs `session.addressables.*` et leurs types déclarants. Pour une classe imbriquée, indiquer le namespace du parent et la forme `Parent+Enfant` dans `owner_type`. Revalider le profil avec `python -B Tools/Profiles/check_installed_client.py --profiles-root Profiles/Local` après toute modification. Le contrôle statique vérifie les déclarations. Seul un relevé en jeu confirme la lecture des requêtes.

Dans `single-window-host.log`, rapprocher `map_load=delayed` de `map_resources` au même instant. Le premier relevé intervient après cinq secondes, puis toutes les trente secondes. Le profilage mémoire ajoute des relevés vers une et trois secondes. Les compteurs de ressources couvrent toutes les sessions et peuvent inclure des chargements indépendants des cartes.

- Si `available=0`, la lecture du cache est indisponible. Les zéros de cette ligne ne permettent aucune conclusion.
- `pending_ops` inclut les groupes et les dépendances. `requests` compte les requêtes accessibles par les fournisseurs. `done` indique combien ont terminé côté Unity parmi les opérations encore en attente. `unreadable` compte les requêtes dont ce statut reste inconnu.
- `progress_min_pct` et `progress_max_pct` bornent les valeurs de [progress](https://docs.unity3d.com/6000.3/Documentation/ScriptReference/AsyncOperation-progress.html) disponibles. La valeur −1 indique une mesure absente. Deux séries identiques ne prouvent pas à elles seules que les requêtes sont les mêmes.
- `callbacks_present` indique les rappels encore inscrits. `completion_events` compte les entrées observées dans la distribution des fins Addressables sur le thread principal. Ce compteur est global. Il ne prouve pas l’exécution du rappel d’une requête précise.

## Vérifier les réglages et la maintenance

- Au démarrage, `upload_buf_pin=1` et `upload_buf_mb=64` indiquent que l’hôte a demandé une taille commune de 64 Mio. Le compteur `upload_buf_sup` recense les changements demandés par le client et écartés. Ces mesures ne donnent ni la taille réellement allouée par Unity ni le gain de mémoire.
- En fenêtre unique, le lanceur et l’hôte laissent le ramasse-miettes utiliser ses réglages par défaut ou ceux hérités du processus parent. Les champs `env_*` de `perf_gc_info` indiquent les valeurs numériques reçues, sans garantir leur prise en compte.
- Chercher le motif de `memory_maintenance=deferred`. Une sonde indisponible ou un déchargement en cours bloque la purge. Si seuls les fournisseurs de ressources restent occupés, le nettoyage des sprites et animations peut reprendre après 120 secondes de report. Le déchargement global reste différé.
- L’hôte réserve le suivi avant de lancer un déchargement. Si cette réservation échoue, `memory_maintenance=action_failed` signale l’échec et une demande ultérieure peut réessayer. Vérifier `memory_maintenance=unload_completed` et son délai pour confirmer la fin effective du déchargement.

Les mesures ne relancent aucun rappel et ne réactivent aucune carte incomplète.
