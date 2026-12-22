# Implémentation

## File SPSC

`primitives/spsc_queue.hpp`. Un tampon circulaire fixe avec un seul écrivain pour `head_` et un seul pour `tail_` : aucun compare-and-swap n'est nécessaire.

- Le producteur écrit la case puis publie `head_` en `release` ; le consommateur lit `head_` en `acquire` avant de lire la case. La même paire sur `tail_` protège la réutilisation des cases.
- Chaque côté lit son propre indice en `relaxed`.
- La capacité est une puissance de deux, le bouclage est donc un masque.
- `head_` et `tail_` sont `alignas(64)` pour éviter le faux partage.

## Pool d'ordres

`primitives/memory_pool.hpp`. Une liste libre sans verrou sur un tableau fixe d'ordres.

La tête est une paire `{époque, indice}` de 32 bits mise à jour par compare-and-swap. L'époque change à chaque opération, ce qui évite le problème ABA d'une pile de pointeurs : une case retirée puis remise entre la lecture et le CAS fait échouer le CAS. Avec une époque de 16 bits, la garantie tient tant que moins de 65 536 opérations ont lieu dans cet intervalle.

Les deux threads utilisent le pool : le producteur alloue, le thread d'appariement libère et alloue les tranches iceberg. Le concept `PoolAllocatable` exige un membre `next_free_idx`.

## Représentation d'un ordre

`book/order_types.hpp`. `Order` occupe 64 octets et est `alignas(64)`, vérifié par `static_assert`. Les prix sont des cents entiers. `next_free_idx` partage une union avec `peak_size`, un ordre n'étant jamais à la fois libre et utilisé.

## Price ladder

`book/price_ladder.{hpp,cpp}`. Chaque côté est un `std::vector<Level>` indexé par `(prix - min) / pas` ; un niveau contient la tête, la queue et la quantité visible totale (12 octets). De 0,00 à 500,00, les deux côtés occupent environ 1,2 Mo et les tableaux par ordre environ 1 Mo.

**Files.** La file FIFO d'un niveau est chaînée par indices du pool et non par pointeurs : `Order::next_in_level` vers l'avant, et un tableau annexe `order_nodes_` dans les deux sens. L'annulation décroche en O(1) à partir des 16 bits de poids faible de l'identifiant.

**Meilleur prix.** Un bit par niveau signale les niveaux non vides. Quand le meilleur niveau se vide, la recherche saute les mots de 64 niveaux vides. Le coût reste linéaire avec la distance jusqu'au prochain ordre, et avec le nombre de mots quand le côté est vide (782 mots). Un second niveau de bitmap le bornerait.

**Callbacks.** `match`, `matchMarket` et `cancel` reçoivent le callback en paramètre template plutôt qu'en `std::function` : il peut être inliné et disparaît à la compilation quand il est absent.

## Moteur

`matching/matching_engine.hpp`.

- Le moteur est un template sur les types de pool et de file ; la référence à mutex de `bench/` réutilise le même code d'appariement.
- Les carnets sont dans une `unordered_map` dont la clé est les 8 octets du symbole lus comme un `uint64_t`.
- Le thread d'appariement est un `std::jthread`. Il scrute la file et cède le processeur quand elle est vide. À l'arrêt, il vide la file avant de terminer.
- L'état iceberg est une `unordered_map` de l'identifiant vers la quantité cachée. Quand une tranche visible est exécutée, un nouvel ordre est alloué et inséré après la passe d'appariement en cours.
- Les transactions et les renouvellements iceberg utilisent des `std::vector` : l'appariement alloue donc sur le tas.

## Mesure du temps

`primitives/latency.hpp`. La latence de traitement est mesurée avec `rdtsc` puis convertie en nanosecondes à partir d'une calibration de 10 ms contre `steady_clock`. La conversion suppose un TSC invariant (drapeaux `constant_tsc` et `nonstop_tsc`). `rdtsc` n'est pas sérialisant : les intervalles très courts sont approximatifs. Tous les échantillons sont conservés en mémoire puis triés à l'affichage.

Les tests utilisent `steady_clock` et soustraient son surcoût médian mesuré.
