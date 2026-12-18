#include "VenteController.h"
#include "../utils/Outils.h"
#include <map>
#include <regex>
#include <set>

using namespace drogon;
using namespace Outils;

static const std::vector<std::string> ROLES_ADMIN = {"ADMIN_ENTREPRISE"};
static const int MAX_ARTICLES = 50; // nombre maximal d'exemplaires par vente

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Une ligne d'achat telle que saisie
struct LigneVente
{
    uint64_t produitId = 0;
    std::string nom;
    std::string reference;
    int quantite = 0;
    double prix = 0;
    int garantieMois = 0;
};

// Tout ce qu'il faut pour enregistrer une vente
struct Vente
{
    HttpRequestPtr req;
    std::function<void(const HttpResponsePtr &)> callback;
    uint64_t uid = 0, entrepriseId = 0, clientId = 0, acquisitionId = 0;
    std::string entrepriseNom, clientNom, clientEmail, clientTelephone, facture, dateAchat;
    std::string typeGarantie, conditions, couverture, exclusions;
    double total = 0;
    int nbBiens = 0;
    std::vector<LigneVente> lignes;
};

// Dernière étape : audit, notification du client et réponse
static void terminerVente(std::shared_ptr<orm::Transaction> trans, std::shared_ptr<Vente> v)
{
    (void)trans; // la transaction est validée quand elle n'est plus référencée

    Json::Value valeur;
    valeur["facture"] = v->facture;
    valeur["client_email"] = v->clientEmail;
    valeur["lignes"] = (Json::UInt64)v->lignes.size();
    valeur["biens"] = v->nbBiens;
    valeur["total"] = v->total;
    valeur["rattachee"] = v->clientId != 0;
    audit(v->req, v->uid, v->entrepriseId, "ACQUISITION_CREEE", "ACQUISITION", v->acquisitionId, valeur);

    if (v->clientId != 0 && v->clientId != v->uid)
    {
        std::string message = v->nbBiens > 1
                                  ? std::to_string(v->nbBiens) + " biens achetés chez " + v->entrepriseNom +
                                        " ont été ajoutés à votre espace."
                                  : "1 bien acheté chez " + v->entrepriseNom + " a été ajouté à votre espace.";
        notifier(v->clientId, "Nouveau bien ajouté", message, "BIEN", "/mes-biens");
    }

    Json::Value corps;
    corps["message"] = "Vente enregistrée.";
    corps["id"] = (Json::UInt64)v->acquisitionId;
    corps["biens"] = v->nbBiens;
    corps["rattachee"] = v->clientId != 0;
    auto resp = HttpResponse::newHttpJsonResponse(corps);
    resp->setStatusCode(k201Created);
    v->callback(resp);
}

// Insère les lignes une à une (récursion), puis les biens et les garanties
static void insererLignes(std::shared_ptr<orm::Transaction> trans, std::shared_ptr<Vente> v, size_t index)
{
    auto erreurTx = [trans, v](const orm::DrogonDbException &e)
    {
        trans->rollback();
        erreurServeur(v->callback, e);
    };

    if (index < v->lignes.size())
    {
        const LigneVente &l = v->lignes[index];
        trans->execSqlAsync(
            "INSERT INTO ACQUISITION_LIGNE (acquisition_id, produit_id, nom_produit, reference_produit, "
            "quantite, prix_unitaire, montant, duree_garantie) "
            "VALUES (?, NULLIF(?, 0), ?, NULLIF(?, ''), ?, ?, ?, NULLIF(?, 0))",
            [=](const orm::Result &)
            { insererLignes(trans, v, index + 1); },
            erreurTx,
            v->acquisitionId, l.produitId, l.nom, l.reference, l.quantite, l.prix, l.quantite * l.prix, l.garantieMois);
        return;
    }

    // Un bien par exemplaire vendu : la table de nombres répète chaque ligne « quantité » fois
    std::string nombres = "SELECT 1 AS n";
    for (int i = 2; i <= MAX_ARTICLES; ++i)
        nombres += " UNION ALL SELECT " + std::to_string(i);

    trans->execSqlAsync(
        "INSERT INTO BIEN_CLIENT (acquisition_ligne_id, utilisateur_id, entreprise_id) "
        "SELECT al.id, NULLIF(?, 0), ? FROM ACQUISITION_LIGNE al "
        "JOIN (" +
            nombres + ") nums ON nums.n <= al.quantite WHERE al.acquisition_id = ?",
        [=](const orm::Result &rb)
        {
            v->nbBiens = static_cast<int>(rb.affectedRows());

            // Une garantie par bien, pour les lignes qui en ont une
            trans->execSqlAsync(
                "INSERT INTO GARANTIE (bien_client_id, type, date_debut, date_fin, conditions, couverture, exclusions) "
                "SELECT b.id, ?, DATE(a.date_achat), DATE_ADD(DATE(a.date_achat), INTERVAL al.duree_garantie MONTH), "
                "NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, '') "
                "FROM BIEN_CLIENT b "
                "JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
                "JOIN ACQUISITION a ON a.id = al.acquisition_id "
                "WHERE a.id = ? AND al.duree_garantie > 0",
                [=](const orm::Result &)
                { terminerVente(trans, v); },
                erreurTx,
                v->typeGarantie, v->conditions, v->couverture, v->exclusions, v->acquisitionId);
        },
        erreurTx,
        v->clientId, v->entrepriseId, v->acquisitionId);
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/ventes
// ------------------------------------------------------------
void VenteController::liste(const HttpRequestPtr &req,
                            std::function<void(const HttpResponsePtr &)> &&callback,
                            uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "SELECT a.id, a.numero_facture, a.date_achat, a.montant_total, a.devise, a.source, "
                     "       (a.utilisateur_id IS NULL) AS en_attente, "
                     "       COALESCE(u.nom, a.client_nom) AS client_nom, COALESCE(u.email, a.client_email) AS client_email, "
                     "       (SELECT COUNT(*) FROM ACQUISITION_LIGNE l WHERE l.acquisition_id = a.id) AS nb_lignes, "
                     "       (SELECT COALESCE(SUM(l.quantite), 0) FROM ACQUISITION_LIGNE l WHERE l.acquisition_id = a.id) AS nb_articles "
                     "FROM ACQUISITION a LEFT JOIN UTILISATEUR u ON u.id = a.utilisateur_id "
                     "WHERE a.entreprise_id = ? ORDER BY a.date_achat DESC, a.id DESC LIMIT 200",
                     [callback](const orm::Result &r)
                     {
                         Json::Value liste(Json::arrayValue);
                         for (const auto &l : r)
                         {
                             Json::Value a;
                             a["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                             a["numero_facture"] = texteOuNull(l, "numero_facture");
                             a["date_achat"] = l["date_achat"].as<std::string>();
                             a["montant_total"] = l["montant_total"].as<double>();
                             a["devise"] = l["devise"].as<std::string>();
                             a["source"] = l["source"].as<std::string>();
                             a["en_attente"] = l["en_attente"].as<int>() != 0;
                             a["client_nom"] = texteOuNull(l, "client_nom");
                             a["client_email"] = texteOuNull(l, "client_email");
                             a["nb_lignes"] = (Json::Int64)l["nb_lignes"].as<int64_t>();
                             a["nb_articles"] = (Json::Int64)l["nb_articles"].as<int64_t>();
                             liste.append(a);
                         }
                         Json::Value corps;
                         corps["ventes"] = liste;
                         callback(HttpResponse::newHttpJsonResponse(corps));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     entrepriseId); });
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/ventes/{acquisitionId}
// Vente, lignes, et biens générés avec leur garantie
// ------------------------------------------------------------
void VenteController::detail(const HttpRequestPtr &req,
                             std::function<void(const HttpResponsePtr &)> &&callback,
                             uint64_t entrepriseId,
                             uint64_t acquisitionId)
{
    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto db = app().getDbClient();
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };
        auto corps = std::make_shared<Json::Value>();

        db->execSqlAsync(
            "SELECT a.id, a.numero_facture, a.date_achat, a.montant_total, a.devise, a.source, "
            "       (a.utilisateur_id IS NULL) AS en_attente, COALESCE(u.nom, a.client_nom) AS client_nom, "
            "       COALESCE(u.email, a.client_email) AS client_email, "
            "       COALESCE(u.telephone, a.client_telephone) AS client_telephone "
            "FROM ACQUISITION a LEFT JOIN UTILISATEUR u ON u.id = a.utilisateur_id "
            "WHERE a.id = ? AND a.entreprise_id = ?",
            [=](const orm::Result &r) {
                if (r.empty())
                {
                    callback(erreur(k404NotFound, "Vente introuvable."));
                    return;
                }
                const auto &l = r[0];
                Json::Value a;
                a["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                a["numero_facture"] = texteOuNull(l, "numero_facture");
                a["date_achat"] = l["date_achat"].as<std::string>();
                a["montant_total"] = l["montant_total"].as<double>();
                a["devise"] = l["devise"].as<std::string>();
                a["source"] = l["source"].as<std::string>();
                a["en_attente"] = l["en_attente"].as<int>() != 0;
                a["client_nom"] = texteOuNull(l, "client_nom");
                a["client_email"] = texteOuNull(l, "client_email");
                a["client_telephone"] = texteOuNull(l, "client_telephone");
                (*corps)["vente"] = a;

                db->execSqlAsync(
                    "SELECT id, nom_produit, reference_produit, quantite, prix_unitaire, montant, duree_garantie "
                    "FROM ACQUISITION_LIGNE WHERE acquisition_id = ? ORDER BY id",
                    [=](const orm::Result &rl) {
                        Json::Value lignes(Json::arrayValue);
                        for (const auto &x : rl)
                        {
                            Json::Value e;
                            e["id"] = (Json::UInt64)x["id"].as<uint64_t>();
                            e["nom_produit"] = x["nom_produit"].as<std::string>();
                            e["reference_produit"] = texteOuNull(x, "reference_produit");
                            e["quantite"] = x["quantite"].as<int>();
                            e["prix_unitaire"] = x["prix_unitaire"].as<double>();
                            e["montant"] = x["montant"].as<double>();
                            e["duree_garantie"] = x["duree_garantie"].isNull() ? Json::Value()
                                                                                : Json::Value(x["duree_garantie"].as<int>());
                            lignes.append(e);
                        }
                        (*corps)["lignes"] = lignes;

                        db->execSqlAsync(
                            "SELECT b.id, b.acquisition_ligne_id, g.type, g.date_debut, g.date_fin, "
                            "       DATEDIFF(g.date_fin, CURDATE()) AS jours_restants "
                            "FROM BIEN_CLIENT b LEFT JOIN GARANTIE g ON g.bien_client_id = b.id "
                            "WHERE b.acquisition_ligne_id IN (SELECT id FROM ACQUISITION_LIGNE WHERE acquisition_id = ?) "
                            "ORDER BY b.id",
                            [=](const orm::Result &rb) {
                                Json::Value biens(Json::arrayValue);
                                for (const auto &x : rb)
                                {
                                    Json::Value e;
                                    e["id"] = (Json::UInt64)x["id"].as<uint64_t>();
                                    e["ligne_id"] = (Json::UInt64)x["acquisition_ligne_id"].as<uint64_t>();
                                    e["garantie_type"] = texteOuNull(x, "type");
                                    e["garantie_debut"] = texteOuNull(x, "date_debut");
                                    e["garantie_fin"] = texteOuNull(x, "date_fin");
                                    e["jours_restants"] = x["jours_restants"].isNull()
                                                              ? Json::Value()
                                                              : Json::Value(x["jours_restants"].as<int>());
                                    biens.append(e);
                                }
                                (*corps)["biens"] = biens;
                                callback(HttpResponse::newHttpJsonResponse(*corps));
                            },
                            erreurBd,
                            acquisitionId);
                    },
                    erreurBd,
                    acquisitionId);
            },
            erreurBd,
            acquisitionId, entrepriseId); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/ventes
// Corps : { client_email, client_nom?, client_telephone?, numero_facture?, date_achat, type_garantie?,
//           couverture?, conditions?, exclusions?,
//           lignes: [ { produit_id?, nom_produit?, reference_produit?, quantite, prix_unitaire, duree_garantie } ] }
// ------------------------------------------------------------
void VenteController::creer(const HttpRequestPtr &req,
                            std::function<void(const HttpResponsePtr &)> &&callback,
                            uint64_t entrepriseId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    auto vente = std::make_shared<Vente>();
    vente->req = req;
    vente->callback = callback;
    vente->uid = idUtilisateur(req);
    vente->entrepriseId = entrepriseId;
    vente->clientEmail = texte(*json, "client_email");
    vente->clientNom = texte(*json, "client_nom");
    vente->clientTelephone = texte(*json, "client_telephone");
    vente->facture = texte(*json, "numero_facture");
    vente->typeGarantie = texte(*json, "type_garantie");
    vente->couverture = texte(*json, "couverture");
    vente->conditions = texte(*json, "conditions");
    vente->exclusions = texte(*json, "exclusions");
    std::string date = texte(*json, "date_achat");
    if (vente->typeGarantie.empty())
        vente->typeGarantie = "COMMERCIALE";

    // 1) Validation des champs
    Json::Value erreurs(Json::objectValue);
    if (vente->clientEmail.empty() || vente->clientEmail.size() > 180 ||
        !std::regex_match(vente->clientEmail, std::regex("^\\S+@\\S+\\.\\S+$")))
        erreurs["client_email"] = "Adresse e-mail du client invalide.";
    if (vente->clientNom.size() > 150)
        erreurs["client_nom"] = "Le nom est trop long.";
    if (!vente->clientTelephone.empty() && !std::regex_match(vente->clientTelephone, std::regex("^\\+237[0-9]{9}$")))
        erreurs["client_telephone"] = "Le numéro doit contenir 9 chiffres après +237.";
    if (vente->facture.size() > 100)
        erreurs["numero_facture"] = "Le numéro de facture est trop long.";
    if (!std::regex_match(date, std::regex("^\\d{4}-\\d{2}-\\d{2}$")))
        erreurs["date_achat"] = "Choisissez la date d'achat.";
    else if (date > trantor::Date::now().toDbStringLocal().substr(0, 10))
        erreurs["date_achat"] = "La date d'achat ne peut pas être dans le futur.";
    if (vente->typeGarantie != "CONSTRUCTEUR" && vente->typeGarantie != "COMMERCIALE" &&
        vente->typeGarantie != "LEGALE" && vente->typeGarantie != "VENDEUR")
        erreurs["type_garantie"] = "Type de garantie invalide.";
    if (vente->couverture.size() > 2000)
        erreurs["couverture"] = "Le texte est trop long.";
    if (vente->conditions.size() > 2000)
        erreurs["conditions"] = "Le texte est trop long.";
    if (vente->exclusions.size() > 2000)
        erreurs["exclusions"] = "Le texte est trop long.";

    std::set<uint64_t> idsProduits;
    const Json::Value &lignesJson = (*json)["lignes"];
    if (!lignesJson.isArray() || lignesJson.empty() || lignesJson.size() > 20)
    {
        erreurs["lignes"] = "Ajoutez entre 1 et 20 lignes d'achat.";
    }
    else
    {
        int numero = 0;
        int totalArticles = 0;
        for (const auto &lj : lignesJson)
        {
            ++numero;
            const std::string prefixe = "Ligne " + std::to_string(numero) + " : ";
            if (!lj.isObject())
            {
                erreurs["lignes"] = prefixe + "format invalide.";
                break;
            }

            LigneVente l;
            l.produitId = entier(lj, "produit_id");
            l.nom = texte(lj, "nom_produit");
            l.reference = texte(lj, "reference_produit");
            l.quantite = lj["quantite"].isInt() ? lj["quantite"].asInt() : 0;
            l.prix = lj["prix_unitaire"].isNumeric() ? lj["prix_unitaire"].asDouble() : -1.0;
            l.garantieMois = lj["duree_garantie"].isInt() ? lj["duree_garantie"].asInt() : 0;

            if (l.produitId == 0 && l.nom.empty())
                erreurs["lignes"] = prefixe + "choisissez un produit ou saisissez son nom.";
            else if (l.nom.size() > 180 || l.reference.size() > 100)
                erreurs["lignes"] = prefixe + "nom ou référence trop long.";
            else if (l.quantite < 1 || l.quantite > MAX_ARTICLES)
                erreurs["lignes"] = prefixe + "la quantité doit être comprise entre 1 et " + std::to_string(MAX_ARTICLES) + ".";
            else if (l.prix < 0.0 || l.prix > 999999999.0)
                erreurs["lignes"] = prefixe + "le prix unitaire est invalide.";
            else if (l.garantieMois < 0 || l.garantieMois > 120)
                erreurs["lignes"] = prefixe + "la garantie doit durer de 0 à 120 mois.";
            if (erreurs.isMember("lignes"))
                break;

            totalArticles += l.quantite;
            vente->total += l.quantite * l.prix;
            if (l.produitId != 0)
                idsProduits.insert(l.produitId);
            vente->lignes.push_back(l);
        }
        if (!erreurs.isMember("lignes") && totalArticles > MAX_ARTICLES)
            erreurs["lignes"] = "Une vente est limitée à " + std::to_string(MAX_ARTICLES) + " exemplaires.";
    }

    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }
    vente->dateAchat = date + " 00:00:00";

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        // 3) Le client a-t-il déjà un compte ? (et nom de l'entreprise pour la notification)
        auto etapeClient = [=]() {
            app().getDbClient()->execSqlAsync(
                "SELECT e.nom AS entreprise_nom, u.id AS client_id, u.nom AS client_nom, u.statut AS client_statut "
                "FROM ENTREPRISE e LEFT JOIN UTILISATEUR u ON LOWER(u.email) = LOWER(?) WHERE e.id = ?",
                [=](const orm::Result &r) {
                    if (r.empty())
                    {
                        callback(erreur(k404NotFound, "Entreprise introuvable."));
                        return;
                    }
                    vente->entrepriseNom = r[0]["entreprise_nom"].as<std::string>();
                    if (!r[0]["client_id"].isNull())
                    {
                        if (r[0]["client_statut"].as<std::string>() != "ACTIF")
                        {
                            Json::Value e(Json::objectValue);
                            e["client_email"] = "Le compte associé à cette adresse est désactivé.";
                            callback(erreurValidation(e));
                            return;
                        }
                        vente->clientId = r[0]["client_id"].as<uint64_t>();
                        vente->clientNom = r[0]["client_nom"].as<std::string>();
                    }

                    // 4) Transaction : vente, lignes, biens, garanties
                    app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                        if (!trans)
                        {
                            callback(erreur(k500InternalServerError, "Erreur serveur."));
                            return;
                        }
                        auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                            trans->rollback();
                            erreurServeur(callback, e);
                        };

                        trans->execSqlAsync(
                            "INSERT INTO ACQUISITION (entreprise_id, utilisateur_id, client_nom, client_email, "
                            "client_telephone, numero_facture, source, date_achat, montant_total, devise, statut) "
                            "VALUES (?, NULLIF(?, 0), NULLIF(?, ''), ?, NULLIF(?, ''), NULLIF(?, ''), 'MANUELLE', ?, ?, 'XAF', 'VALIDEE')",
                            [=](const orm::Result &ri) {
                                vente->acquisitionId = ri.insertId();
                                insererLignes(trans, vente, 0);
                            },
                            erreurTx,
                            entrepriseId, vente->clientId, vente->clientNom, vente->clientEmail, vente->clientTelephone,
                            vente->facture, vente->dateAchat, vente->total);
                    });
                },
                erreurBd,
                vente->clientEmail, entrepriseId);
        };

        // 2) Les produits du catalogue doivent exister, être actifs et appartenir à l'entreprise
        if (idsProduits.empty())
        {
            etapeClient();
            return;
        }
        std::string liste;
        for (uint64_t id : idsProduits)
            liste += (liste.empty() ? "" : ",") + std::to_string(id);  // identifiants numériques : sans risque d'injection

        app().getDbClient()->execSqlAsync(
            "SELECT id, nom, reference FROM PRODUIT WHERE entreprise_id = ? AND statut = 'ACTIF' AND id IN (" + liste + ")",
            [=](const orm::Result &r) {
                std::map<uint64_t, std::pair<std::string, std::string>> trouves;
                for (const auto &l : r)
                    trouves[l["id"].as<uint64_t>()] = {l["nom"].as<std::string>(), l["reference"].as<std::string>()};

                for (size_t i = 0; i < vente->lignes.size(); ++i)
                {
                    LigneVente &l = vente->lignes[i];
                    if (l.produitId == 0)
                        continue;
                    auto it = trouves.find(l.produitId);
                    if (it == trouves.end())
                    {
                        Json::Value e(Json::objectValue);
                        e["lignes"] = "Ligne " + std::to_string(i + 1) + " : produit introuvable ou désactivé.";
                        callback(erreurValidation(e));
                        return;
                    }
                    l.nom = it->second.first;        // le nom et la référence viennent du catalogue
                    l.reference = it->second.second;
                }
                etapeClient();
            },
            erreurBd,
            entrepriseId); });
}