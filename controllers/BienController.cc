#include "BienController.h"
#include "../utils/Outils.h"

using namespace drogon;
using namespace Outils;

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// ------------------------------------------------------------
// GET /api/v1/client/biens/{id}
// ------------------------------------------------------------
void BienController::detail(const HttpRequestPtr &req,
                            std::function<void(const HttpResponsePtr &)> &&callback,
                            uint64_t id)
{
    uint64_t uid = idUtilisateur(req);
    auto db = app().getDbClient();
    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };
    auto corps = std::make_shared<Json::Value>();

    // 1) Le bien (doit appartenir à l'utilisateur)
    db->execSqlAsync(
        "SELECT b.id, al.nom_produit, al.reference_produit, al.prix_unitaire, al.duree_garantie, "
        "       p.marque, p.modele, p.description AS produit_description, "
        "       e.id AS entreprise_id, e.nom AS entreprise_nom, e.telephone AS entreprise_telephone, "
        "       e.email AS entreprise_email, e.ville AS entreprise_ville, "
        "       a.date_achat, a.numero_facture "
        "FROM BIEN_CLIENT b "
        "JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
        "JOIN ACQUISITION a ON a.id = al.acquisition_id "
        "JOIN ENTREPRISE e ON e.id = b.entreprise_id "
        "LEFT JOIN PRODUIT p ON p.id = al.produit_id "
        "WHERE b.id = ? AND b.utilisateur_id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Bien introuvable."));
                return;
            }

            const auto &l = r[0];
            Json::Value bien;
            bien["id"] = (Json::UInt64)l["id"].as<uint64_t>();
            bien["nom"] = l["nom_produit"].as<std::string>();
            bien["reference"] = texteOuNull(l, "reference_produit");
            bien["marque"] = texteOuNull(l, "marque");
            bien["modele"] = texteOuNull(l, "modele");
            bien["description"] = texteOuNull(l, "produit_description");
            bien["prix"] = l["prix_unitaire"].as<double>();
            bien["duree_garantie"] = l["duree_garantie"].isNull() ? Json::Value() : Json::Value(l["duree_garantie"].as<int>());
            bien["date_achat"] = l["date_achat"].as<std::string>();
            bien["facture"] = texteOuNull(l, "numero_facture");

            Json::Value entreprise;
            entreprise["id"] = (Json::UInt64)l["entreprise_id"].as<uint64_t>();
            entreprise["nom"] = l["entreprise_nom"].as<std::string>();
            entreprise["telephone"] = texteOuNull(l, "entreprise_telephone");
            entreprise["email"] = texteOuNull(l, "entreprise_email");
            entreprise["ville"] = texteOuNull(l, "entreprise_ville");
            bien["entreprise"] = entreprise;
            (*corps)["bien"] = bien;

            // 2) Toutes les garanties du bien, la plus récente en premier
            db->execSqlAsync(
                "SELECT id, type, date_debut, date_fin, conditions, couverture, exclusions, statut, "
                "       DATEDIFF(date_fin, CURDATE()) AS jours_restants, "
                "       DATEDIFF(CURDATE(), date_debut) AS jours_ecoules, "
                "       DATEDIFF(date_fin, date_debut) AS jours_total "
                "FROM GARANTIE WHERE bien_client_id = ? ORDER BY date_fin DESC",
                [=](const orm::Result &rg)
                {
                    Json::Value garanties(Json::arrayValue);
                    for (const auto &g : rg)
                    {
                        int restants = g["jours_restants"].as<int>();
                        int ecoules = g["jours_ecoules"].as<int>();
                        int total = g["jours_total"].as<int>();

                        int progression = total > 0 ? ecoules * 100 / total : 100;
                        if (progression < 0)
                            progression = 0;
                        if (progression > 100)
                            progression = 100;

                        std::string etat = "active";
                        if (restants < 0)
                            etat = "expiree";
                        else if (restants <= 30)
                            etat = "bientot";

                        Json::Value j;
                        j["id"] = (Json::UInt64)g["id"].as<uint64_t>();
                        j["type"] = g["type"].as<std::string>();
                        j["date_debut"] = g["date_debut"].as<std::string>();
                        j["date_fin"] = g["date_fin"].as<std::string>();
                        j["conditions"] = texteOuNull(g, "conditions");
                        j["couverture"] = texteOuNull(g, "couverture");
                        j["exclusions"] = texteOuNull(g, "exclusions");
                        j["statut"] = g["statut"].as<std::string>();
                        j["jours_restants"] = restants;
                        j["progression"] = progression;
                        j["etat"] = etat;
                        garanties.append(j);
                    }
                    (*corps)["garanties"] = garanties;

                    // 3) Tickets déjà ouverts pour ce bien
                    db->execSqlAsync(
                        "SELECT id, reference, titre, statut, created_at FROM TICKET "
                        "WHERE bien_client_id = ? AND utilisateur_id = ? "
                        "ORDER BY created_at DESC, id DESC LIMIT 20",
                        [=](const orm::Result &rt)
                        {
                            Json::Value tickets(Json::arrayValue);
                            for (const auto &t : rt)
                            {
                                Json::Value j;
                                j["id"] = (Json::UInt64)t["id"].as<uint64_t>();
                                j["reference"] = t["reference"].as<std::string>();
                                j["titre"] = t["titre"].as<std::string>();
                                j["statut"] = t["statut"].as<std::string>();
                                j["created_at"] = t["created_at"].as<std::string>();
                                tickets.append(j);
                            }
                            (*corps)["tickets"] = tickets;
                            callback(HttpResponse::newHttpJsonResponse(*corps));
                        },
                        erreurBd,
                        id, uid);
                },
                erreurBd,
                id);
        },
        erreurBd,
        id, uid);
}